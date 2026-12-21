#include "periodic_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/action_receipts.hpp>
#include <loom_ai/gateway.hpp>
#include <loom_ai/schedule_session.hpp>
#include <loom_ai/scheduled_workflow_calendar.hpp>
#include <QAbstractButton>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTimeEdit>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QSpinBox>
#include <QTemporaryDir>
#include <iostream>

namespace {
using namespace loom_ai::ports;
constexpr qint64 minute = 60000;
const QStringList stages{"--periodic-create", "--periodic-first", "--periodic-second", "--periodic-reopen"};
const QString seed = "请只回复数字 51742。";
const QString prompt = "请用一句话总结资料，务必原样保留五位活动编号。";
const QString filename = "periodic.txt";
const QByteArray document = "活动编号为 73648。";
const QString cron = "* * * * *";

QByteArray sha(const QByteArray& data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex(); }
qint64 now() { return QDateTime::currentMSecsSinceEpoch(); }

// A test-owned checkpoint only. Never edit the Session or Harness stores.
QString checkpoint(const QDir& root) { return root.filePath("periodic-test.json"); }

QJsonObject previous(const QDir& root)
{
    QFile file(checkpoint(root));
    verify(file.open(QIODevice::ReadOnly), "periodic checkpoint missing");
    const auto record = QJsonDocument::fromJson(file.readAll()).object();
    const auto due = record.value("first").toString().toLongLong();
    verify(due > 0 && due % minute == 0 && !record.value("history").toString().isEmpty() &&
           !record.value("session").toString().isEmpty() && !record.value("schedule").toString().isEmpty(),
           "invalid periodic checkpoint");
    return record;
}

class PeriodicCases {
public:
    PeriodicCases(InstalledHost& app, QDir root, QString modelId, unsigned short port)
        : host(app), workspace(std::move(root)), model(std::move(modelId)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey})),
          schedules(host.service<ScheduleSessionPort>({scheduleSessionKey})),
          receipts(host.service<ActionReceiptPort>({actionReceiptsKey})),
          calendar(host.service<ScheduledWorkflowCalendarPort>({scheduledWorkflowCalendarKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& next) { state = next; });
        }));
        until([this] { return listener && state.agentAvailable; }, "periodic workflow services unavailable");
    }

    void create()
    {
        host.showChat();
        verify(state.sessions.isEmpty() && state.selectedId.isEmpty(), "periodic workspace was not clean");
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        until([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model settings not saved");
        verifyRoute();
        send(seed);
        completed(1);
        verify(!state.selectedId.isEmpty() && read().rows.isEmpty(), "seed did not create a fresh session");

        QTemporaryDir source(workspace.filePath("source-XXXXXX"));
        verify(source.isValid(), "cannot isolate approved source");
        QFile file(source.filePath(filename));
        verify(file.open(QIODevice::NewOnly | QIODevice::WriteOnly) && file.write(document) == document.size(),
               "cannot create synthetic material");
        file.close();
        send("/schedule");
        click("LoomAiScheduledWorkflowChoose");
        auto* picker = control<QFileDialog>("LoomAiScheduledWorkflowPicker");
        picker->setDirectory(source.path());
        picker->selectFile(filename);
        const auto selected = picker->selectedFiles();
        verify(selected.size() == 1 && QFileInfo(selected.first()) == QFileInfo(file),
               "unexpected material");
        static_cast<QDialog*>(picker)->accept();
        control<QPlainTextEdit>("LoomAiScheduledWorkflowPrompt")->setPlainText(prompt);
        auto* kind = control<QComboBox>("LoomAiScheduledWorkflowKind");
        const int index = kind->findData("cron");
        verify(index >= 0, "Cron missing");
        kind->setCurrentIndex(index);
        control<QLineEdit>("LoomAiScheduledWorkflowCron")->setText(cron);
        control<QComboBox>("LoomAiScheduledWorkflowZone")->setCurrentText("UTC");
        control<QSpinBox>("LoomAiScheduledWorkflowMaxRuns")->setValue(2);
        auto* expires = control<QDateTimeEdit>("LoomAiScheduledWorkflowExpires");
        expires->setDateTime(QDateTime::currentDateTime().addSecs(600));
        const auto expiry = expires->dateTime().toUTC().toString(Qt::ISODateWithMs);
        for (int attempt = 0; attempt < 2; ++attempt) {
            click("LoomAiScheduledWorkflowReviewButton");
            const QPointer<QDialog> dialog = control<QDialog>("LoomAiScheduledWorkflowReviewDialog");
            verify(control<QLabel>("LoomAiScheduledWorkflowReviewModel")->text() == model &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewEndpoint")->text() == endpoint &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewRule")->text().contains(cron) &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewZone")->text() == "UTC" &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewMaxRuns")->text() == "2" &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewExpires")->text().contains(expiry) &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewMaterial")->text() == filename &&
                   control<QLabel>("LoomAiScheduledWorkflowReviewSha256")->text() == QString::fromLatin1(sha(document)) &&
                   control<QPlainTextEdit>("LoomAiScheduledWorkflowReviewPrompt")->toPlainText() == prompt &&
                   control<QPlainTextEdit>("LoomAiScheduledWorkflowReviewPreview")->toPlainText().toUtf8() == document &&
                   read().rows.isEmpty(), "incomplete review or grant created without consent");
            if (!attempt) {
                dialog->reject();
                until([&] { return !dialog; }, "declined review remained open");
                verify(read().rows.isEmpty(), "declined grant persisted");
            }
        }
        // Leave time to arm the schedule and shut down before the first minute boundary.
        until([] { return now() % minute < 45000; }, "could not align approval with UTC minute", 18000);
        const auto expected = (now() / minute + 1) * minute;
        click("LoomAiScheduledWorkflowConfirm");
        const auto row = settledRow(0, expected);
        verify(now() < expected && state.turns.size() == 1 && source.remove() && !QFileInfo::exists(file.fileName()),
               "source still present or occurrence already admitted");
        record = {{"first", QString::number(expected)}, {"history", read().historyId},
                  {"session", state.selectedId}, {"schedule", row.id}};
        verifyJournal(0, expected);
        verifyList(row);
        save(0);
    }

    void recover(int stage)
    {
        record = previous(workspace);
        const auto id = record.value("session").toString();
        const auto first = record.value("first").toString().toLongLong();
        const int admitted = qMin(stage, 2);
        verifyRoute();
        until([&] { return !state.sessions.isEmpty(); }, "session not restored");
        verify(state.sessions.size() == 1 && state.sessions.first().id == id, "wrong conversation on restart");
        // Do not open the drawer, resubmit a prompt or reapprove the material to start a due run.
        settled(sessions.invoke([id](SessionPort& port) { return port.command({SessionAction::Select, id, {}}); }));
        verify(state.selectedId == id && read().historyId == record.value("history").toString(), "history changed");
        completed(1 + admitted);
        const auto row = settledRow(admitted, first);
        verify(row.id == record.value("schedule").toString(), "grant replaced after restart");
        verifyJournal(admitted, first);
        host.showChat();
        send("/schedule");
        verifyList(row);
        if (stage == 3) {
            // Cross multiple timer polls after the third slot. A transient duplicate also fails.
            QElapsedTimer observation;
            observation.start();
            until([&] {
                verify(!state.busy && state.turns.size() == 3, "exhausted schedule replayed after restart");
                return observation.elapsed() >= 2800;
            }, "timer observation failed", 5000);
            verifyJournal(admitted, first);
            verifyList(settledRow(admitted, first));
        }
        save(stage);
    }

private:
    void verifyRoute() const
    {
        auto gateway = host.service<GatewayPort>({gatewayKey});
        checked(gateway.withService([this](GatewayPort& port) {
            const auto route = port.current();
            verify(route.model == model && route.endpoint == endpoint && !route.hasCredential, "unexpected model route");
        }));
    }

    template<class T> T* visible(const char* name) const
    {
        auto* page = host.chat();
        if (!page) return nullptr;
        for (auto* item : page->findChildren<T*>(QString::fromLatin1(name)))
            if (item->isVisible()) return item;
        return nullptr;
    }

    template<class T> T* control(const char* name) const
    {
        T* item = nullptr;
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            item = visible<T>(name);
            return item && item->isEnabled();
        }, name);
        return item;
    }

    void click(const char* name) const { control<QAbstractButton>(name)->click(); }
    void send(const QString& text) const
    {
        control<QPlainTextEdit>("LoomAiComposer")->setPlainText(text);
        click("LoomAiSend");
    }

    ScheduleSnapshot read() const
    {
        ScheduleSnapshot value;
        checked(schedules.withService([&](ScheduleSessionPort& port) { value = port.schedules(); }));
        if (!value.error.isEmpty()) throw std::runtime_error(value.error.toStdString());
        verify(value.available && value.recurring && value.sessionId == state.selectedId && !value.historyId.isEmpty(),
               "wrong schedule scope or missing workflow capability");
        return value;
    }

    ScheduledWorkflowRow settledRow(int count, qint64 first) const
    {
        const bool done = count == 2;
        ScheduledWorkflowRow row;
        until([&] {
            const auto rows = read().rows;
            verify(rows.size() <= 1, "duplicate workflow");
            if (rows.isEmpty()) return false;
            row = rows.first();
            return row.admittedRuns == count && row.canCancel == !done &&
                   row.status == (done ? "已达到次数上限" : "已安排") &&
                   (done || row.dueAtUtcMs == first + count * minute);
        }, "wrong approval count or next due time");
        verify(!row.id.isEmpty() && row.rule && row.rule->kind == ReminderCalendarKind::Cron &&
               row.rule->timeZone == "UTC" && row.rule->expression == cron && row.approvedRuns == 2 &&
               row.templateId.isEmpty() && row.materialName == filename && row.model == model,
               "approved recurring definition changed");
        return row;
    }

    void verifyList(const ScheduledWorkflowRow& row) const
    {
        auto* list = control<QListWidget>("LoomAiScheduledWorkflowRows");
        until([&] {
            if (list->count() != 1) return false;
            const auto* item = list->item(0);
            return item->data(Qt::UserRole).toString() == row.id &&
                   item->data(Qt::UserRole + 1).toBool() == row.canCancel && item->text().contains(row.status) &&
                   item->text().contains(cron) && item->text().contains("UTC") &&
                   item->text().contains(QString("%1/2").arg(row.admittedRuns));
        }, "scheduled workflow list differs from the saved grant");
    }

    void verifyJournal(int count, qint64 first) const
    {
        // The v1 recurring scope is the SHA-256 of the namespaced history ID.
        const auto scope = QString::fromLatin1(sha("loom.ai.recurring-workflow/v1:" + read().historyId.toLatin1()));
        QElapsedTimer poll;
        until([&] {
            if (poll.isValid() && poll.elapsed() < 80) return false;
            poll.start();
            QVector<RecurringWorkflowEntry> entries;
            checked(calendar.withService([&](ScheduledWorkflowCalendarPort& port) { entries = checked(port.list(scope)); }));
            verify(entries.size() == 1, "missing or duplicated Harness timer");
            const auto& entry = entries.first();
            verify(entry.definition.id == record.value("schedule").toString() &&
                   entry.definition.conversationId == state.selectedId && entry.firstAtUtcMs == first,
                   "wrong timer owner or first occurrence");
            return entry.lastAcknowledgedAtUtcMs == (count ? first + (count - 1) * minute : 0) &&
                   !entry.pendingAtUtcMs && entry.cancelled == (count == 2) &&
                   entry.nextAtUtcMs == (count == 2 ? 0 : first + count * minute);
        }, "Harness did not acknowledge the exact approved occurrence");
    }

    void completed(int expected) const
    {
        until([&] {
            if (!state.error.isEmpty()) throw std::runtime_error(state.error.toStdString());
            verify(state.turns.size() <= expected, "duplicate scheduled dispatch");
            if (state.turns.size() != expected) return false;
            for (const auto& turn : state.turns) {
                if (!turn.error.isEmpty()) throw std::runtime_error(turn.error.toStdString());
                verify(!turn.cancelled && turn.pendingActionId.isEmpty(), "cancelled run or repeated approval");
                if (turn.running) return false;
            }
            return !state.busy;
        }, "scheduled workflow did not finish", 90000);
    }

    void save(int stage)
    {
        const QPointer<QDialog> dialog = control<QDialog>("LoomAiScheduledWorkflowDialog");
        dialog->reject();
        until([&] { return !dialog; }, "workflow dialog remained open on shutdown");
        const auto before = record.value("runs").toArray();
        QJsonArray runs;
        QStringList ids;
        verify(!state.busy && state.turns.size() == 1 + qMin(stage, 2), "unexpected final run count");
        for (const auto& turn : state.turns) {
            verify(!turn.runId.isEmpty() && !ids.contains(turn.runId) && !turn.answer.trimmed().isEmpty() &&
                   turn.model == model && turn.endpoint == endpoint, "invalid saved run or route");
            if (ids.isEmpty()) verify(!turn.agent && turn.prompt == seed, "direct seed changed");
            else {
                verify(turn.agent && turn.presetId == "material-workflow" && turn.prompt == prompt &&
                       turn.answer.contains("73648") && turn.references.size() == 1, "approved source lost");
                checked(receipts.withService([&](ActionReceiptPort& port) {
                    const auto receipt = port.lookup(turn.runId, "workflow-read");
                    verify(receipt.status == ActionReceiptStatus::Completed && receipt.harnessApproved &&
                           receipt.ownerCheckout && receipt.toolName == "read_material" && receipt.runId == turn.runId &&
                           receipt.references == turn.references && receipt.materialId == turn.references.first() &&
                           receipt.snapshotSha256 == sha(document) && receipt.resultSha256 == sha(document),
                           "read receipt is missing or points to a different snapshot");
                }));
            }
            ids.append(turn.runId);
            const auto index = runs.size();
            runs.append(QJsonObject{{"id", turn.runId}, {"answer", QString::fromLatin1(sha(turn.answer.toUtf8()))}});
            if (index < before.size()) verify(before.at(index) == runs.at(index), "prior run or answer changed");
        }
        if (stage < 3) {
            record.insert("runs", runs);
            QSaveFile file(checkpoint(workspace));
            const auto bytes = QJsonDocument(record).toJson();
            verify(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(),
                   "could not save test checkpoint");
        }
        std::cout << stages.at(stage).toStdString() << ": verified " << (runs.size() - 1)
                  << " scheduled summaries and their approval receipts.\n" << std::flush;
    }

    InstalledHost& host;
    QDir workspace;
    QString model, endpoint;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<ScheduleSessionPort> schedules;
    plugin_runtime::ServiceRef<ActionReceiptPort> receipts;
    plugin_runtime::ServiceRef<ScheduledWorkflowCalendarPort> calendar;
    SessionSnapshot state;
    QJsonObject record;
    std::unique_ptr<SessionSubscription> listener;
};
}

bool preparePeriodic(const QDir& workspace, const QString& stage)
{
    const int index = stages.indexOf(stage);
    if (index < 0) return false;
    if (index == 0) {
        verify(workspace.exists() && workspace.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
               "use a new empty periodic test profile");
        return true;
    }
    const auto record = previous(workspace);
    verify(record.value("runs").toArray().size() == index, "periodic phases out of order");
    const auto due = record.value("first").toString().toLongLong() + (index - 1) * minute;
    const auto remaining = due - now();
    verify(remaining <= minute && (remaining > 0 || index == 3), "workbench was not offline before its UTC occurrence");
    until([&] { return now() >= due + 200; }, "UTC occurrence not reached", 63000);
    return true;
}

void exercisePeriodic(InstalledHost& host, const QDir& packages, const QDir& workspace,
                      const QString& model, unsigned short port, const QString& stage)
{
    const int index = stages.indexOf(stage);
    verify(index >= 0 && port && !model.isEmpty(), "missing periodic stage or loopback settings");
    if (!index) {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
        host.install(packages.filePath("loom_ai_tool_materials.pluginpkg"), "org.loom.ai.tool.materials");
        host.install(packages.filePath("loom_ai_agent.pluginpkg"), "org.loom.ai.agent");
    }
    for (const auto* id : {"llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials"})
        host.installed(QString("org.loom.ai.") + id);
    // 冷启动时配置已恢复，定时器和回执仍可能在不同的子实例中排队发布。
    until([&] {
        return host.published<SessionPort>(sessionKey) && host.published<ScheduleSessionPort>(scheduleSessionKey) &&
            host.published<ActionReceiptPort>(actionReceiptsKey) &&
            host.published<ScheduledWorkflowCalendarPort>(scheduledWorkflowCalendarKey);
    }, "periodic services did not publish after recovery");
    PeriodicCases test(host, workspace, model, port);
    if (index) test.recover(index);
    else test.create();
}
