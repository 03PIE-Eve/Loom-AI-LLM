#include "lifecycle_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/auto_compaction.hpp>
#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTextBrowser>
#include <iostream>
#include <optional>

namespace {
using namespace loom_ai::ports;

// Keep observing the installed services independently of the UI's lifetime.
class Lifecycle {
    enum class Decision { Decline, Approve, Revoke };
public:
    explicit Lifecycle(InstalledHost& app) : host(app), sessions(app.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& snapshot) { state = snapshot; });
        }));
        verify(bool(listener), "cannot observe the installed Session");
    }

    void exercise(bool minimal)
    {
        verify(state.turns.size() == 2 && !state.selectedId.isEmpty(), "expected the two direct replies");
        const auto original = state.selectedId;
        command(SessionAction::Select);
        stop();
        archive();
        detach(minimal);
        archive();
        if (minimal) {
            command(SessionAction::Select, original);
            verify(state.selectedId == original && state.turns.size() == 2, "desktop switch lost direct history");
            return;
        }

        host.setEnabled("org.loom.ai.compaction", true);
        host.showChat();
        const auto summaries = host.service<SessionSummaryPort>({sessionSummaryKey});
        checked(summaries.withService([this](SessionSummaryPort& service) {
            summaryListener = service.watch([this](const SummarySnapshot& snapshot) { summary = snapshot; });
        }));
        wait([&] { return summaryListener && summary.available; }, "Compaction did not bind to Session");
        manual();
        archive();
        consent(Decision::Decline);
        consent(Decision::Approve);
        automatic();
        archive();
        summaryListener.reset();
        host.setEnabled("org.loom.ai.compaction", false);
        host.showChat();
        consent(Decision::Revoke);
        command(SessionAction::Select, original);
        verify(state.selectedId == original && state.turns.size() == 2, "lost the original direct conversation");
    }

    void attachments(const QDir& workspace, const QString& model, const QString& endpoint, const QString& stage)
    {
        const auto configure = [&](const QString& name) {
            openInstalledModelSettings();
            control<QLineEdit>("LoomAiModelId")->setText(name);
            control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
            click("LoomAiSaveModel");
            wait([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model settings not saved");
        };
        if (stage == "--grant-compaction") {
            configure(model);
            permission(false);
            document(workspace, "first.txt", "请仅输出附件中的五位活动编号。", "73169", false);
            consent(Decision::Approve);
            return;
        }
        verify(state.sessions.size() == 1 && !workspace.exists("first.txt"), "unexpected compaction profile");
        command(SessionAction::Select, state.sessions.first().id);
        if (stage == "--measure-attachment") {
            permission(true);
            verify(state.turns.size() == 1 && !state.historyApproval.isEmpty(), "missing history consent");
            document(workspace, "second.txt", "请仅输出第二份附件的五位活动编号。", "83257", false);
            document(workspace, "third.txt", "请只回复本轮附件中的五位活动编号。", "94526", true);
            configure(model + "-different");
            configure(model);
            permission(false);
            std::cout << "Measured two approved attachments. Round-trip model changes revoked consent.\n" << std::flush;
        } else {
            permission(false);
            verify(state.turns.size() == 3, "reopening lost a measured turn");
        }
    }

private:
    template<class T>
    T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(id)))
                if (item->isVisible()) return item;
        return nullptr;
    }

    void wait(const std::function<bool()>& condition, const char* message, int timeout = 10000) const
    {
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            if (!summary.error.isEmpty()) throw std::runtime_error(summary.error.toStdString());
            if (!state.turns.isEmpty() && !state.turns.last().error.isEmpty())
                throw std::runtime_error(state.turns.last().error.toStdString());
            return condition();
        }, message, timeout);
    }

    template<class T>
    T* control(const char* id) const
    {
        T* result = nullptr;
        wait([&] { result = visible<T>(id); return result && result->isEnabled(); }, id);
        return result;
    }

    void click(const char* id) const { control<QAbstractButton>(id)->click(); }

    ModelRoute permission(bool expected, bool supported = true) const
    {
        ModelRoute route;
        checked(host.service<GatewayPort>(gatewayKey).withService([&](GatewayPort& port) { route = port.current(); }));
        AutoCompactionState grant;
        auto settings = host.service<AutoCompactionSessionPort>({autoCompactionSessionKey});
        wait([&] {
            checked(settings.withService([&](AutoCompactionSessionPort& port) { grant = port.autoCompaction(route); }));
            return grant.supported == supported && !grant.historyId.isEmpty() && grant.enabled == expected;
        }, expected ? "missing automatic compaction grant" : "unexpected automatic compaction grant");
        return route;
    }

    void consent(Decision decision)
    {
        const bool revoke = decision == Decision::Revoke;
        const bool accept = decision == Decision::Approve;
        const bool supported = host.published<MeasuredCompactionPort>(measuredCompactionKey);
        const auto route = permission(revoke, supported);
        if (!visible<QAbstractButton>("LoomAiSessionMenu")) click("LoomAiSessionsToggle");
        click("LoomAiSessionMenu");
        QMenu* menu = nullptr;
        QAction* action = nullptr;
        wait([&] {
            for (auto* item : host.chat()->findChildren<QMenu*>()) {
                if (!item->isVisible()) continue;
                action = item->findChild<QAction*>("LoomAiAutoCompaction");
                if (action) { menu = item; return true; }
            }
            return false;
        }, "automatic compaction setting missing");
        verify(action->isEnabled() && action->isCheckable() && action->isChecked() == revoke,
               "automatic compaction setting did not reflect the current grant");
        action->trigger();
        menu->close();
        if (!revoke) {
            auto* dialog = control<QDialog>("LoomAiAutoCompactionConsent");
            const auto text = control<QLabel>("LoomAiConfirmMessage")->text();
            verify(text.contains(route.model) && text.contains(route.endpoint), "missing route in compaction consent");
            permission(false);
            if (accept) verify(dialog->grab().save("start-auto-consent.png"), "cannot capture compaction consent");
            click(accept ? "LoomAiApprove" : "LoomAiReject");
            wait([&] { return !visible<QDialog>("LoomAiAutoCompactionConsent"); }, "consent still open");
        }
        permission(accept, supported);
        click("LoomAiSessionsToggle");
    }

    void document(const QDir& root, const QString& name, const QString& question, const QString& number, bool current)
    {
        const auto count = state.turns.size();
        send("/attach");
        auto* picker = control<QFileDialog>("LoomAiDocumentPicker");
        picker->selectFile(root.filePath(name));
        static_cast<QDialog*>(picker)->accept();
        control<QAbstractButton>("LoomAiRemoveAttachment");
        send(question);
        control<QDialog>(count ? "LoomAiHistoryConsent" : "LoomAiApproveAttachment");
        verify(control<QLabel>("LoomAiConfirmMessage")->text().contains(name), "wrong attachment in consent");
        click(current ? "LoomAiCurrentOnly" : "LoomAiApprove");
        wait([&] { return state.turns.size() == count + 1 && !state.busy; }, "attachment did not settle", 75000);
        verify(state.turns.last().answer.contains(number), "missing number from synthetic attachment");
    }

    void command(SessionAction action, const QString& id = {})
    {
        settled(sessions.invoke([action, id](SessionPort& service) { return service.command({action, id, {}}); }));
    }

    void archive()
    {
        verify(!state.selectedId.isEmpty() && !state.busy, "cannot archive an unfinished lifecycle case");
        command(SessionAction::Archive, state.selectedId);
        verify(state.selectedId.isEmpty() && state.turns.isEmpty(), "expected a fresh conversation after archival");
    }

    void reopen()
    {
        const auto id = state.selectedId;
        command(SessionAction::Select);
        command(SessionAction::Select, id);
    }

    void send(const QString& text)
    {
        auto* editor = control<QPlainTextEdit>("LoomAiComposer");
        verify(!editor->isReadOnly(), "composer cannot send a lifecycle message");
        editor->setPlainText(text);
        click("LoomAiSend");
    }

    void complete(const QString& prompt)
    {
        const int count = state.turns.size();
        send(prompt);
        wait([&] { return state.turns.size() == count + 1 && !state.busy; }, "direct question did not settle", 120000);
        const auto& reply = state.turns.last();
        verify(!reply.agent && !reply.cancelled && reply.prompt == prompt && !reply.answer.trimmed().isEmpty(),
               "direct question did not complete with its original input");
    }

    void stop()
    {
        send("请写一篇三千字的虚构旅行日记，分成三十段，逐段描述沿途见闻。");
        auto* button = control<QAbstractButton>("LoomAiStop");
        verify(state.turns.size() == 1 && state.turns.first().running, "no live request to stop");
        const auto id = state.turns.first().runId;
        button->click();
        wait([&] { return !state.busy && !visible<QAbstractButton>("LoomAiStop"); }, "stop did not settle");
        reopen();
        verify(state.turns.size() == 1 && state.turns.first().runId == id && state.turns.first().cancelled &&
               !state.turns.first().running, "stopped generation was not durably cancelled");
        std::cout << "Stopped a long response and reopened its cancelled turn.\n" << std::flush;
    }

    /** @brief 跨越界面退出观察同一运行，三包用真实桌面，四包用会话 UI。 */
    void detach(bool desktop)
    {
        send("请从 1 数到 60，每行一个数字，按顺序列完所有数字，不要省略。");
        wait([&] { return !state.turns.isEmpty() && !state.turns.first().answer.isEmpty(); },
             "no streamed model output before UI detach", 75000);
        const auto run = state.turns.first();
        verify(run.running, "response finished before UI detach");
        const QPointer<QWidget> oldPage(host.chat());
        if (desktop) host.detachDesktop();
        else host.setEnabled("org.loom.ai.ui", false);
        wait([&] { return !oldPage && !host.chat(); }, "UI plugin did not release the conversation");
        verify(state.busy, "run was no longer active when the conversation UI detached");
        wait([&] { return !state.busy; }, "session did not finish while UI was disabled", 75000);
        verify(state.turns.size() == 1, "detaching UI lost or duplicated the streamed turn");
        const auto finished = state.turns.first();
        verify(finished.runId == run.runId && !finished.cancelled && finished.answer.startsWith(run.answer) &&
               finished.answer.size() > run.answer.size(), "detaching UI interrupted the live response");
        if (desktop) host.reattachDesktop();
        else host.setEnabled("org.loom.ai.ui", true);
        host.showChat();
        auto* restored = control<QTextBrowser>("LoomAiReply");
        verify(!restored->toPlainText().isEmpty() && !visible<QAbstractButton>("LoomAiStop") &&
               state.turns.size() == 1 && state.turns.first().runId == run.runId && state.turns.first().answer == finished.answer,
               "reattached UI did not display the same completed response");
        std::cout << "Restored streaming run " << run.runId.toStdString()
                  << (desktop ? " after desktop remount." : " after UI remount.") << std::endl;
    }

    void restore(const QString& expected, const QString& capture = {})
    {
        reopen();
        send("/compact");
        verify(summary.activeText == expected && control<QPlainTextEdit>("LoomAiActiveSummary")->toPlainText() == expected,
               "active summary missing after reopening");
        if (!capture.isEmpty())
            verify(control<QDialog>("LoomAiSummary")->grab().save(capture), "cannot capture the active summary");
        click("LoomAiRestoreSummary");
        wait([&] { return !visible<QDialog>("LoomAiSummary") && !summary.busy && summary.activeText.isEmpty(); },
             "restore did not clear the summary");
        reopen();
        verify(summary.sessionId == state.selectedId && summary.activeText.isEmpty(), "summary returned after restoration");
    }

    void manual()
    {
        const QString note = QStringLiteral("这是一条合成记录。图书馆周三安排了绘本分享活动，"
                                           "上午十点开放，地点为一层阅览室，预留八个座位。");
        const auto first = note.repeated(8) + "请只回答活动在周几举行。";
        complete(first);
        complete("只回答座位数量。");
        const auto turns = state.turns;
        send("/compact");
        auto* range = control<QComboBox>("LoomAiSummaryRange");
        verify(range->count() == 2, "manual summary omitted completed turns");
        range->setCurrentIndex(0);
        verify(range->currentData().toString() == turns.first().runId, "wrong summary boundary");
        click("LoomAiInspectSummary");
        const auto source = control<QPlainTextEdit>("LoomAiSummarySource")->toPlainText();
        verify(source.contains(first) && !source.contains(turns.last().prompt), "manual preview exceeded the chosen range");
        click("LoomAiGenerateSummary");
        wait([&] { return !summary.busy && !summary.previewId.isEmpty(); }, "summary preview did not settle", 75000);
        const auto preview = summary.previewText;
        verify(!preview.isEmpty() && summary.activeText.isEmpty() &&
               control<QPlainTextEdit>("LoomAiSummaryPreview")->toPlainText() == preview,
               "preview was already applied or not shown");
        verify(control<QDialog>("LoomAiSummary")->grab().save("start-manual-summary.png"), "cannot capture preview");
        click("LoomAiApplySummary");
        wait([&] { return !visible<QDialog>("LoomAiSummary") && !summary.busy && summary.activeText == preview; },
             "accepted summary was not applied");
        restore(preview);
        verifyHistory(turns);
        std::cout << "Previewed, applied, reopened and restored a manual summary.\n" << std::flush;
    }

    void verifyHistory(const QVector<SessionTurn>& turns) const
    {
        verify(state.turns.size() == turns.size(), "summary changed turn count");
        for (int i = 0; i < turns.size(); ++i)
            verify(state.turns[i].runId == turns[i].runId && state.turns[i].prompt == turns[i].prompt &&
                   state.turns[i].answer == turns[i].answer, "summary rewrote a saved question or answer");
    }

    TokenBudget measure(const QString& question) const
    {
        GatewayRequest request;
        for (const auto& turn : state.turns) {
            request.messages.append({"user", turn.prompt});
            request.messages.append({"assistant", turn.answer});
        }
        request.messages.append({"user", question});
        std::optional<plugin_runtime::Task<TokenBudget>> pending;
        checked(host.service<GatewayPort>({gatewayKey}).withService([&](GatewayPort& gateway) {
            request.route = gateway.current();
            verify(request.route.endpoint == loopbackEndpoint(), "expected local tokenization");
            pending.emplace(gateway.measure(request));
        }));
        return settled(*pending);
    }

    void automatic()
    {
        // Calibrate against this model's actual tokenizer and context limit. Cross the
        // reply reserve only on turn three, retaining space for the latest exchange.
        const auto sample = [](int rows) {
            return QStringLiteral("模拟校准数据。以下各行都是重复的测试样本。\n") +
                   QStringLiteral("A1 B2 C3 D4 E5 F6 G7 H8 I9 J0\n").repeated(rows) +
                   QStringLiteral("以上数据无需复述，请只回复数字 42。");
        };
        const auto base = measure(sample(0));
        const auto delta = measure(sample(16)).promptTokens - base.promptTokens;
        const auto limit = base.contextLimit;
        verify(limit >= 2048 && limit <= 256 * 1024 && delta > 0, "unsupported tokenizer budget for this fixture");
        const auto reserve = qMin(1024, limit / 4);
        const auto tooLarge = sample((limit - reserve / 2 - base.promptTokens) * 16 / delta);
        auto* editor = control<QPlainTextEdit>("LoomAiComposer");
        editor->setPlainText(tooLarge);
        auto* submit = control<QAbstractButton>("LoomAiSend");
        submit->click();
        until([&] {
            auto* error = visible<QLabel>("LoomAiError");
            return error && error->text().contains("上下文预算") && submit->isEnabled();
        }, "oversized first question did not report its budget", 30000);
        verify(state.turns.isEmpty() && state.selectedId.isEmpty() && editor->toPlainText() == tooLarge,
               "oversized input was committed or its draft lost");
        host.capture("start-over-budget.png");
        std::cout << "Rejected an oversized first turn without losing the draft.\n" << std::flush;
        const auto first = sample((limit * 2 / 5 - base.promptTokens) * 16 / delta);
        editor->setPlainText(first);
        submit->click();
        wait([&] { return state.turns.size() == 1 && !state.busy; }, "shortened question did not settle", 75000);
        verify(state.turns.first().prompt == first && !state.turns.first().answer.trimmed().isEmpty(),
               "shortened prompt did not replace the refused draft");
        complete("请只回复数字 43。");
        verify(summary.activeText.isEmpty(), "short context was summarized prematurely");
        const auto offset = measure(sample(0)).promptTokens;
        const auto question = sample((limit - reserve / 2 - offset) * 16 / delta);
        const auto measured = measure(question);
        verify(measured.contextLimit == limit && measured.promptTokens > limit - reserve && measured.promptTokens < limit,
               "synthetic conversation missed the automatic compaction threshold");
        complete(question);
        verify(summary.sessionId == state.selectedId && !summary.activeText.isEmpty() && summary.previewId.isEmpty(),
               "automatic compaction did not produce an active summary");
        const auto turns = state.turns;
        const auto active = summary.activeText;
        restore(active, "start-automatic-summary.png");
        verifyHistory(turns);
        std::cout << "Auto-compacted " << measured.promptTokens << "/" << limit
                  << " context tokens and restored every saved turn.\n" << std::flush;
    }

    InstalledHost& host;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    SessionSnapshot state;
    SummarySnapshot summary;
    std::unique_ptr<SessionSubscription> listener, summaryListener;
};
}

void exerciseLifecycle(InstalledHost& host, bool minimal)
{
    Lifecycle(host).exercise(minimal);
}

void exerciseMeasuredAttachments(InstalledHost& host, const QDir& packages, const QDir& workspace, const QString& model,
                                 unsigned short port, const QString& stage)
{
    verify(port && !model.isEmpty(), "missing local compaction test route");
    if (stage == "--grant-compaction") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
    }
    host.showChat();
    Lifecycle(host).attachments(workspace, model, QString("http://127.0.0.1:%1/v1/chat/completions").arg(port), stage);
}
