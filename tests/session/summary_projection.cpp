#include "context_compaction.hpp"
#include "session_controller.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QDialog>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <functional>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;
using View = loom::ai::ui::WorkbenchView;
namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}
template<class Check> void waitFor(Check check)
{
    QElapsedTimer time;
    time.start();
    while (!check() && time.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    require(check(), "session did not settle");
}

void send(View& view, const QString& text, bool includeHistory, const std::function<void()>& beforeConsent = {})
{
    auto* prompt = view.findChild<QPlainTextEdit*>("loomAiPrompt");
    auto* send = view.findChild<QPushButton*>("loomAiSend");
    const auto reports = view.findChildren<QPushButton*>("loomAiReport").size();
    prompt->setPlainText(text);
    waitFor([&] { return send->isEnabled(); });
    send->click();
    QDialog* box = nullptr;
    for (auto* candidate : view.findChildren<QDialog*>("loomAiHistoryConsent"))
        if (candidate->isVisible()) box = candidate;
    require(box, "consent for prior material-derived answers was skipped");
    auto* button = box->findChild<QPushButton*>(includeHistory ? "loomAiIncludeHistory" : "loomAiOmitHistory");
    require(button, "history scope choices missing");
    if (beforeConsent) beforeConsent();
    button->click();
    waitFor([&] { return view.findChildren<QPushButton*>("loomAiReport").size() > reports; });
}

void compactionRejectsUnapprovedText()
{
    const HistorySubmission input{"chat", "key", "next", "vllm", "model", {}};
    const QVector<ContextSummaryTurn> turns{{"run", "original question", "original answer"}};
    const HistorySummary changed{"chat", "run", "authorized summary", {}, "model", "invalid digest"};
    auto approved = summaryContextMessages(turns, 1, changed.text);
    const auto rejects = [&](const std::optional<HistorySummary>& summary) {
        const auto result = compactContext(input, turns, summary, approved, true, false, [] { return false; });
        require(result.error.contains(QStringLiteral("待发送的历史已变化")) && !result.summary &&
                result.previous.isEmpty(), "compaction tried to measure a different scope from the approved messages");
    };
    rejects(changed);
    approved = summaryContextMessages(turns, 0);
    approved.first().toolCallId = QStringLiteral("unexpected-call");
    rejects({});
}
}

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QTemporaryDir dir;
    try {
        compactionRejectsUnapprovedText();
        const auto endpoint = QStringLiteral("http://127.0.0.1:1/v1/chat/completions");
        const QString covered = "ORIGINAL_PREFIX - this public turn contains more text than its shorter approved summary.";
        const QString summary = "CHOSEN_SUMMARY";
        QString conversation;
        QString retryTask;
        {
            HistoryStore db(dir.path());
            HistorySubmission input{{}, "first", covered, "vllm", "first-model", endpoint};
            input.materials.append({"sample.md", "ONLY-ON-DISK", true, endpoint});
            const auto first = db.submit(input);
            conversation = first.conversationId;
            db.finish(first.runId, first.attemptId, HistoryOutcome::Completed, "original answer");
            input = {conversation, "second", "SUFFIX_QUESTION", "vllm", "first-model", endpoint};
            const auto next = db.submit(input);
            db.finish(next.runId, next.attemptId, HistoryOutcome::Completed, "SUFFIX_ANSWER");
            db.applySummary({conversation, first.runId, summary, endpoint, "first-model",
                             contextSummaryDigest(conversation, {{first.runId, covered, "original answer"}})});
            input = {conversation, "failed", "ORIGINAL_RETRY", "vllm", "first-model", endpoint};
            const auto failed = db.submit(input);
            retryTask = failed.taskId;
            db.finish(failed.runId, failed.attemptId, HistoryOutcome::Failed, "prior failure");
        }
        QSettings settings(dir.filePath("models.ini"), QSettings::IniFormat);
        settings.setValue("model", "first-model");
        settings.setValue("endpoint", endpoint);
        QVector<ModelRequest> calls;
        auto model = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled&, const TextDelta&) {
            calls.append(request);
            return ModelResult{ModelStatus::Completed, {}, "answered", {}};
        }, nullptr);
        SessionController controller(dir.path(), model);
        controller.bindTo({});
        auto page = controller.createPage();
        auto& view = *static_cast<View*>(page.get());
        view.show();
        waitFor([&] { return view.findChildren<QPushButton*>("loomAiReport").size() == 2; });
        view.modelSettingsRequested("vllm", "first-model", endpoint, {}, false, false, true, false);
        send(view, "first follow-up", true, [&] {
            view.modelSettingsRequested("vllm", "first-model", endpoint, {}, false, false, false, false);
        });
        send(view, "fresh question", false);
        view.modelSettingsRequested("vllm", "another-model", endpoint, {}, false, false, false, false);
        send(view, "different model", true);
        view.fullHistoryRequested(conversation);
        view.modelSettingsRequested("vllm", "first-model", endpoint, {}, false, false, false, false);
        send(view, "restored", true);
        auto* prompt = view.findChild<QPlainTextEdit*>("loomAiPrompt");
        auto* submit = view.findChild<QPushButton*>("loomAiSend");
        prompt->setPlainText("must stay in draft");
        waitFor([&] { return submit->isEnabled(); });
        submit->click();
        auto* stale = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        require(stale && stale->objectName() == "loomAiHistoryConsent", "missing history consent");
        view.modelSettingsRequested("vllm", "another-model", endpoint, {}, false, false, false, false);
        stale->findChild<QPushButton*>("loomAiIncludeHistory")->click();
        require(prompt->toPlainText() == "must stay in draft", "obsolete consent discarded a draft");
        view.retryRequested(retryTask);
        auto* noRetry = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        require(noRetry && noRetry->objectName() == "loomAiRetryConsent", "retry skipped scope confirmation");
        noRetry->reject();
        view.retryRequested(retryTask);
        auto* retry = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        require(retry && retry->objectName() == "loomAiRetryConsent", "cannot retry after cancellation");
        retry->findChild<QPushButton*>("loomAiConfirmRetry")->click();
        waitFor([&] { return view.findChildren<QPushButton*>("loomAiReport").size() == 7; });
        const auto drained = controller.stop();
        waitFor([&] { return drained.isReady(); });
        require(calls.size() == 5 && calls[0].messages.size() == 4, "stale consent or wrong projected prefix size");
        require(calls[0].messages[0].content.contains(summary) && !calls[0].messages[0].content.contains(covered) &&
                calls[0].messages[1].content == "SUFFIX_QUESTION" && calls[0].messages[2].content == "SUFFIX_ANSWER",
                "approved prefix or unchanged suffix was not projected correctly");
        require(calls[1].messages.size() == 1 && calls[1].messages[0].content == "fresh question",
                "denial must omit summaries as well as raw history");
        require(calls[2].messages.first().content == covered && calls[3].messages.first().content == covered,
                "route change or explicit restore reused a stored summary");
        require(calls[4].messages.size() == 1 && calls[4].messages.first().content == "ORIGINAL_RETRY" &&
                calls[4].config.model == "first-model", "retry must use its original confirmed scope");
        HistoryStore db(dir.path());
        require(!db.activeSummary(conversation) && db.turns(conversation).first().text == "original answer",
                "original history did not survive restoration");
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
