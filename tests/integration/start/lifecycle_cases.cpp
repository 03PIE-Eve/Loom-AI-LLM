#include "lifecycle_cases.hpp"
#include "../installed_host.hpp"

#include <loom_ai/compaction.hpp>
#include <QAbstractButton>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTextBrowser>
#include <iostream>
#include <optional>

namespace {
using namespace loom_ai::ports;

// Keep observing the installed services independently of the UI's lifetime.
class Lifecycle {
public:
    explicit Lifecycle(InstalledHost& app) : host(app), sessions(app.service<SessionPort>({sessionKey}))
    {
        checked(sessions.withService([this](SessionPort& service) {
            listener = service.subscribe([this](const SessionSnapshot& snapshot) { state = snapshot; });
        }));
        verify(listener && state.turns.size() == 2 && !state.selectedId.isEmpty(), "expected the two direct replies");
    }

    void exercise()
    {
        const auto original = state.selectedId;
        command(SessionAction::Select);
        stop();
        archive();
        detach();
        archive();

        host.setEnabled("org.loom.ai.compaction", true);
        host.showChat();
        const auto summaries = host.service<SessionSummaryPort>({sessionSummaryKey});
        checked(summaries.withService([this](SessionSummaryPort& service) {
            summaryListener = service.watch([this](const SummarySnapshot& snapshot) { summary = snapshot; });
        }));
        wait([&] { return summaryListener && summary.available; }, "Compaction did not bind to Session");
        manual();
        archive();
        automatic();
        archive();
        summaryListener.reset();
        host.setEnabled("org.loom.ai.compaction", false);
        host.showChat();
        command(SessionAction::Select, original);
        verify(state.selectedId == original && state.turns.size() == 2, "lost the original direct conversation");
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

    void detach()
    {
        send("请从 1 数到 60，每行一个数字，按顺序列完所有数字，不要省略。");
        wait([&] { return !state.turns.isEmpty() && !state.turns.first().answer.isEmpty(); },
             "no streamed model output before UI detach", 75000);
        const auto run = state.turns.first();
        verify(run.running, "response finished before UI detach");
        const QPointer<QWidget> oldPage(host.chat());
        host.setEnabled("org.loom.ai.ui", false);
        wait([&] { return !oldPage && !host.chat(); }, "UI plugin did not release the conversation");
        verify(state.busy, "run was no longer active when the conversation UI detached");
        wait([&] { return !state.busy; }, "session did not finish while UI was disabled", 75000);
        verify(state.turns.size() == 1, "detaching UI lost or duplicated the streamed turn");
        const auto finished = state.turns.first();
        verify(finished.runId == run.runId && !finished.cancelled && finished.answer.startsWith(run.answer) &&
               finished.answer.size() > run.answer.size(), "detaching UI interrupted the live response");
        host.setEnabled("org.loom.ai.ui", true);
        host.showChat();
        auto* restored = control<QTextBrowser>("LoomAiReply");
        verify(!restored->toPlainText().isEmpty() && !visible<QAbstractButton>("LoomAiStop") &&
               state.turns.size() == 1 && state.turns.first().runId == run.runId && state.turns.first().answer == finished.answer,
               "reattached UI did not display the same completed response");
        std::cout << "Session continued streaming with UI disabled and restored the same result.\n" << std::flush;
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
            verify(request.route.endpoint == "http://127.0.0.1:8000/v1/chat/completions", "expected local tokenization");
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
        const auto first = sample((limit * 2 / 5 - base.promptTokens) * 16 / delta);
        complete(first);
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

void exerciseLifecycle(InstalledHost& host)
{
    Lifecycle(host).exercise();
}
