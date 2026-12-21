#include "workspace_review_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/workspace_review_session.hpp>
#include <QAbstractButton>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <iostream>

namespace {
using namespace loom_ai::ports;

class Review {
public:
    Review(InstalledHost& app, QDir profile, QString modelName, unsigned short port)
        : host(app), root(std::move(profile)), model(std::move(modelName)),
          endpoint(QString("http://127.0.0.1:%1/v1/chat/completions").arg(port)),
          sessions(host.service<SessionPort>({sessionKey})),
          reviews(host.service<WorkspaceReviewSessionPort>({workspaceReviewSessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& value) { state = value; });
        }));
        QFile file(root.filePath("fixture.json"));
        verify(file.open(QIODevice::ReadOnly), "missing synthetic review data");
        const auto fixture = QJsonDocument::fromJson(file.readAll()).object();
        prompts = fixture["prompts"].toArray();
        answers = fixture["answers"].toArray();
        changes = fixture["changes"].toArray();
        verify(listener && !state.agentAvailable && prompts.size() == 2 && answers.size() == 2 && changes.size() == 3,
               "invalid direct-only review fixture");
    }

    void base()
    {
        openInstalledModelSettings();
        control<QLineEdit>("LoomAiEndpoint")->setText(endpoint);
        control<QLineEdit>("LoomAiModelId")->setText(model);
        click("LoomAiSaveModel");
        wait([&] { return !visible<QDialog>("LoomAiModelSettings"); }, "model settings did not close");
        command({SessionAction::CreateWorkspace, {}, "Unlinked"});
        verify(generation().isEmpty() && !visible<QCheckBox>("LoomAiReviewThisTurn"),
               "review offered without Files");
    }

    void live()
    {
        wait([&] { return !generation().isEmpty(); }, "Files review provider was not published");
        command({SessionAction::CreateWorkspace, {}, "Review notebook"});
        const auto workspace = state.selectedWorkspaceId;
        verify(!workspace.isEmpty() && !visible<QCheckBox>("LoomAiReviewThisTurn"),
               "review appeared before the workspace had a root");
        command({SessionAction::SetWorkspaceRoot, workspace, QDir(root.filePath("records")).canonicalPath()});
        auto* optIn = control<QCheckBox>("LoomAiReviewThisTurn");
        verify(!optIn->isChecked(), "review enabled by binding or browsing the directory");
        const auto owner = space("Review notebook");
        verify(owner.id == workspace && !owner.rootIdentity.isEmpty(), "review workspace missing");
        denyGrant({owner.id, owner.rootIdentity, generation() + "-retired"});
        denyGrant({owner.id, owner.rootIdentity + "-wrong", generation()});
        denyGrant({space("Unlinked").id, owner.rootIdentity, generation()});

        optIn->click();
        verify(optIn->isChecked(), "review checkbox did not accept explicit opt-in");
        command({SessionAction::Select, {}, space("Unlinked").id});
        wait([&] { return !visible<QCheckBox>("LoomAiReviewThisTurn"); }, "review available on an unrelated workspace");
        command({SessionAction::Select, {}, workspace});
        optIn = control<QCheckBox>("LoomAiReviewThisTurn");
        verify(!optIn->isChecked(), "switching workspaces retained an old opt-in");
        optIn->click();
        send(0);
        verify(!control<QCheckBox>("LoomAiReviewThisTurn")->isChecked(), "opt-in leaked into the next turn");
        const auto first = inspect(false);
        auto wrong = first;
        wrong.historyId += "-foreign";
        denyPreview(wrong);
        wrong = first;
        wrong.sessionId += "-foreign";
        denyPreview(wrong);
        wrong = first;
        wrong.metadata += " ";
        denyPreview(wrong);

        send(1);
        const auto repeated = inspect(false);
        verify(repeated.historyId == first.historyId && repeated.metadata == first.metadata &&
               repeated.runId == first.runId, "ordinary follow-up changed the first review");
        wrong = first;
        wrong.runId = state.turns.last().runId;
        denyPreview(wrong);
        command({SessionAction::Select, {}, space("Unlinked").id});
        verify(list(first.sessionId).isEmpty(), "old session reviews visible in another workspace");
        denyPreview(first);
    }

    void reopen()
    {
        verify(!root.exists("records/notes/entry.md") && !root.exists("records/arrival.txt"),
               "old files were not removed before cold start");
        verify(state.sessions.size() == 1, "wrong conversation count on cold start");
        command({SessionAction::Select, state.sessions.first().id, {}});
        wait([&] { return !state.busy && state.turns.size() == 2; }, "reviewed conversation did not reopen");
        verify(!control<QCheckBox>("LoomAiReviewThisTurn")->isChecked(), "cold start inherited review permission");
        for (int i = 0; i < state.turns.size(); ++i)
            verify(state.turns[i].prompt == prompts[i].toString() && state.turns[i].answer == answers[i].toString(),
                   "cold start changed a question or answer");
        auto expired = inspect(true);
        denyPreview(expired);
        expired.previewAvailable = true;
        denyPreview(expired);
        verify(!state.busy && !visible<QAbstractButton>("LoomAiStop"), "cold preview started a new request");
    }

private:
    QString generation() const
    {
        QString token;
        checked(reviews.withService([&](WorkspaceReviewSessionPort& service) { token = service.reviewGeneration(); }));
        return token;
    }

    QVector<WorkspaceReviewInfo> list(const QString& id) const
    {
        QVector<WorkspaceReviewInfo> items;
        checked(reviews.withService([&](WorkspaceReviewSessionPort& service) { items = service.reviews(id); }));
        return items;
    }

    SessionWorkspace space(const QString& name) const
    {
        for (const auto& item : state.workspaces) if (item.name == name) return item;
        throw std::runtime_error("missing fixture workspace");
    }

    void denyGrant(WorkspaceReviewGrant grant)
    {
        SubmitIntent intent;
        intent.submissionId = "stale-" + grant.workspaceId + "-" + QString::number(grant.generation.size());
        intent.workspaceId = state.selectedWorkspaceId;
        intent.text = "Rejected stale review scope";
        checked(host.service<ModelSettingsPort>({modelSettingsKey}).withService([&](ModelSettingsPort& settings) {
            intent.route = settings.current();
        }));
        verify(intent.route.endpoint == endpoint && intent.route.model == model, "temporary model was not restored");
        plugin_runtime::CancellationSource stop;
        auto task = reviews.invoke([intent, grant, token = stop.token()](WorkspaceReviewSessionPort& service) {
            return service.submitWithReview(intent, grant, {}, token);
        });
        until([&] { return task.isReady(); }, "review grant validation did not settle");
        verify(!task.tryResult()->hasValue() && !state.busy && state.turns.isEmpty(),
               "review accepted a stale root, workspace or provider");
    }

    void denyPreview(WorkspaceReviewInfo item) const
    {
        auto report = std::make_shared<WorkspaceReviewReport>();
        const auto task = reviews.invoke([item, report](WorkspaceReviewSessionPort& service) {
            return service.previewReview(item, report);
        });
        until([&] { return task.isReady(); }, "invalid review did not settle");
        verify(!task.tryResult()->hasValue() && report->changes.isEmpty(), "expired or mismatched review leaked a diff");
    }

    void send(int index)
    {
        auto* input = control<QPlainTextEdit>("LoomAiComposer");
        input->setPlainText(prompts[index].toString());
        verify(control<QCheckBox>("LoomAiReviewThisTurn")->isChecked() == (index == 0), "wrong per-turn review mode");
        auto* submit = control<QAbstractButton>("LoomAiSend");
        QFile boundary(root.filePath(QString("send-%1").arg(index)));
        verify(boundary.open(QIODevice::WriteOnly | QIODevice::NewOnly), "duplicate send boundary");
        boundary.close();
        submit->click();
        wait([&] { return !state.busy && state.turns.size() == index + 1 && !state.turns.last().running; },
             "reviewed or ordinary answer did not settle");
        const auto& turn = state.turns.last();
        verify(turn.prompt == prompts[index].toString() && turn.answer == answers[index].toString() &&
               !turn.cancelled && !turn.agent && turn.references.isEmpty() && turn.materialName.isEmpty() &&
               turn.searchMetadata.isEmpty(), "review changed the direct answer or attached a material");
    }

    WorkspaceReviewInfo inspect(bool cold) const
    {
        WorkspaceReviewInfo review;
        QAbstractButton* open = nullptr;
        wait([&] {
            const auto items = list(state.selectedId);
            if (items.size() != 1 || items.first().previewAvailable == cold) return false;
            review = items.first();
            for (auto* candidate : host.chat()->findChildren<QAbstractButton*>("LoomAiOpenWorkspaceReview")) {
                if (!candidate->isVisible()) continue;
                verify(!open && candidate->property("runId").toString() == state.turns.first().runId,
                       "wrong or duplicate review card");
                open = candidate;
            }
            return open != nullptr;
        }, "missing single-turn review card or incorrect preview lifetime");
        verify(!review.historyId.isEmpty() && review.sessionId == state.selectedId &&
               review.runId == state.turns.first().runId && !review.metadata.contains("REVIEW_PRIVATE_"),
               "incorrect review ownership or private text in metadata");
        const auto metadata = QJsonDocument::fromJson(review.metadata.toUtf8()).object();
        verify(metadata["state"].toString() == "complete" && metadata["files"].toArray().size() == changes.size(),
               "missing complete review metadata");

        open->click();
        auto* dialog = control<QDialog>("LoomAiWorkspaceReview");
        auto* files = control<QListWidget>("LoomAiWorkspaceReviewFiles");
        auto* status = control<QLabel>("LoomAiWorkspaceReviewStatus");
        auto* diff = control<QPlainTextEdit>("LoomAiWorkspaceReviewDiff");
        wait([&] {
            return files->count() == changes.size() && status->text().contains(QStringLiteral("本地采集时间")) &&
                   status->text().contains(QStringLiteral("差异正文已释放")) == cold &&
                   diff->toPlainText().contains(cold ? QStringLiteral("已释放") : QStringLiteral("REVIEW_PRIVATE_"));
        }, "missing diff or incorrect local capture time and retention status");
        verify(diff->isReadOnly(), "workspace diff is editable");
        for (const auto& item : changes) {
            const auto row = item.toObject();
            QListWidgetItem* selected = nullptr;
            for (int i = 0; i < files->count(); ++i) {
                auto* candidate = files->item(i);
                if (candidate->data(Qt::UserRole).toString() == row["path"].toString()) {
                    verify(!selected, "duplicate review row");
                    selected = candidate;
                }
            }
            verify(selected && selected->text().contains(row["path"].toString()) &&
                   selected->data(Qt::UserRole + 1).toString() == row["kind"].toString() &&
                   selected->data(Qt::UserRole + 2).toInt() == row["added"].toInt() &&
                   selected->data(Qt::UserRole + 3).toInt() == row["removed"].toInt(),
                   "missing relative path or wrong change type or counts");
            files->setCurrentItem(selected);
            const auto text = diff->toPlainText();
            if (cold) {
                verify(text == QStringLiteral("此文件的差异正文已释放。"), "cold review re-read the live workspace");
            } else {
                const auto lines = text.split('\n');
                for (const auto& line : row["lines"].toArray())
                    verify(lines.contains(line.toString()), "wrong line numbers, signs or synthetic diff bytes");
                verify(!text.contains("AFTER_REVIEW") && !text.contains("OUTSIDE") && !text.contains("UNTRACKED"),
                       "review re-read a later or out-of-root file");
            }
        }
        if (cold || state.turns.size() == 1) {
            const auto target = cold ? "start-workspace-review-cold.png" : "start-workspace-review-live.png";
            verify(dialog->grab().save(target), "failed to capture the installed review dialog");
        }
        click("LoomAiCloseWorkspaceReview");
        wait([&] { return !visible<QDialog>("LoomAiWorkspaceReview"); }, "review pane did not close");
        return review;
    }

    void command(SessionCommand command)
    {
        settled(sessions.invoke([command](SessionPort& service) { return service.command(command); }));
    }

    template<class T> T* visible(const char* id) const
    {
        if (auto* page = host.chat())
            for (auto* item : page->findChildren<T*>(QString::fromLatin1(id)))
                if (item->isVisible()) return item;
        return nullptr;
    }

    void wait(const std::function<bool()>& done, const char* message) const
    {
        until([&] {
            if (auto* error = visible<QLabel>("LoomAiError"); error && !error->text().isEmpty())
                throw std::runtime_error(error->text().toStdString());
            if (!state.turns.isEmpty() && !state.turns.last().error.isEmpty())
                throw std::runtime_error(state.turns.last().error.toStdString());
            return done();
        }, message, 15000);
    }

    template<class T> T* control(const char* id) const
    {
        T* result = nullptr;
        wait([&] { result = visible<T>(id); return result && result->isEnabled(); }, id);
        return result;
    }

    void click(const char* id) const { control<QAbstractButton>(id)->click(); }
    InstalledHost& host;
    QDir root;
    QString model, endpoint;
    QJsonArray prompts, answers, changes;
    plugin_runtime::ServiceRef<SessionPort> sessions;
    plugin_runtime::ServiceRef<WorkspaceReviewSessionPort> reviews;
    SessionSnapshot state;
    std::unique_ptr<SessionSubscription> listener;
};
}

void exerciseWorkspaceReview(InstalledHost& host, const QDir& packages, const QDir& workspace,
                             const QString& model, unsigned short port, const QString& stage)
{
    verify(port && !model.isEmpty() && workspace.exists("fixture.json"), "invalid review stage parameters");
    if (stage == "--workspace-review-base") {
        host.install(packages.filePath("loom_ai_llm.pluginpkg"), "org.loom.ai.llm");
        host.configureHistory(workspace.filePath("history"));
    } else if (stage == "--workspace-review-live") {
        host.install(packages.filePath("loom_ai_tool_files.pluginpkg"), "org.loom.ai.tool.files");
    }
    verify(!host.hasExtension("org.loom.ai.agent") && !host.hasExtension("org.loom.ai.harness"),
           "local review must work without Agent and Harness");
    host.showChat();
    Review test(host, workspace, model, port);
    if (stage == "--workspace-review-base") test.base();
    else if (stage == "--workspace-review-live") test.live();
    else if (stage == "--workspace-review-reopen") test.reopen();
    else throw std::runtime_error("unknown workspace review stage");
    std::cout << stage.toStdString() << " passed.\n" << std::flush;
}
