#include "installed_auto_compaction.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>

namespace {

void confirmOptIn(InstalledHost& host, bool enable)
{
    control<QPushButton>(host, "loomAiModel")->click();
    auto* dialog = control<QDialog>(host, "loomAiModelSettings");
    auto* toggle = dialog->findChild<QCheckBox*>("loomAiAutoCompactContext");
    auto* actions = dialog->findChild<QDialogButtonBox*>("loomAiModelActions");
    verify(toggle && toggle->isEnabled() && toggle->isChecked() != enable && actions,
        "installed model settings did not expose the expected route-scoped opt-in");
    if (enable) {
        toggle->click();
        actions->button(QDialogButtonBox::Save)->click();
    } else {
        dialog->reject();
    }
}

QString fixturePrompt(const QDir& trial, const QString& name)
{
    QFile fixture(trial.filePath(name + ".txt"));
    verify(fixture.open(QIODevice::ReadOnly), "could not open the synthetic prompt");
    const auto prompt = QString::fromUtf8(fixture.readAll());
    verify(!prompt.isEmpty(), "synthetic prompt is empty");
    return prompt;
}

void waitForAnswer(InstalledHost& host, const QString& reply)
{
    until([&] {
        return answersWith(host, reply) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "installed direct chat did not complete the controlled response", 60000);
}

void sendFixture(InstalledHost& host, const QDir& trial, const QString& name, const QString& reply)
{
    submit(host, fixturePrompt(trial, name));
    waitForAnswer(host, reply);
}

void cancelCompaction(InstalledHost& host, const QDir& trial)
{
    const auto prompt = fixturePrompt(trial, "cancel");
    submit(host, prompt);
    auto* stop = control<QPushButton>(host, "loomAiStop");
    until([&] { return QFile::exists(trial.filePath("held-auto-summary")) && stop->isEnabled() && stop->isVisible(); },
        "automatic summary did not reach the held pre-admission response");
    stop->click();
    until([&] {
        return stop->isHidden() && control<QPushButton>(host, "loomAiSend")->isEnabled() &&
            control<QPlainTextEdit>(host, "loomAiPrompt")->toPlainText() == prompt &&
            control<QLabel>(host, "loomAiStatus")->text().contains(QStringLiteral("已取消"));
    }, "stopping automatic compaction did not preserve the original draft");
}

QDialog* requestHistoryScope(InstalledHost& host, const QString& prompt)
{
    submit(host, prompt);
    QDialog* scope = nullptr;
    until([&] {
        for (auto* dialog : host.chat()->findChildren<QDialog*>("loomAiHistoryConsent")) {
            if (dialog->isVisible()) {
                scope = dialog;
                return true;
            }
        }
        return false;
    }, "a text question after attachments should request the exact history scope");
    return scope;
}

void chooseHistoryScope(InstalledHost& host, const QString& prompt, bool include)
{
    auto* scope = requestHistoryScope(host, prompt);
    auto* button = scope->findChild<QPushButton*>(include ? "loomAiIncludeHistory" : "loomAiOmitHistory");
    verify(button && button->isEnabled(), "history scope action was unavailable");
    button->click();
}

void exerciseAuthorizedHistory(InstalledHost& host, const QDir& trial, const QString& phase)
{
    if (phase == "auto-compaction-seed") {
        sendFixture(host, trial, "first", "COMPACT_FIRST_73");
        sendFixture(host, trial, "second", "COMPACT_SECOND_18");
        confirmOptIn(host, true);
        return;
    }
    confirmOptIn(host, false);
    until([&] {
        auto* image = host.chat()->findChild<QLabel*>("loomAiHistoryImage");
        return image && image->text().contains("synthetic-existing-image.png") &&
            answersWith(host, "COMPACT_FIRST_73") == 1 && answersWith(host, "COMPACT_SECOND_18") == 1;
    }, "installed history did not restore the earlier attachment turn and answers");

    auto* summary = control<QPushButton>(host, "loomAiContextSummary");
    if (phase == "auto-compaction-reuse") {
        const auto current = fixturePrompt(trial, "below");
        requestHistoryScope(host, current)->reject();
        auto* prompt = control<QPlainTextEdit>(host, "loomAiPrompt");
        auto* send = control<QPushButton>(host, "loomAiSend");
        until([&] { return send->isEnabled() && prompt->toPlainText() == current; },
            "dismissing history consent changed the current draft");
        chooseHistoryScope(host, current, false);
        waitForAnswer(host, "COMPACT_BELOW_42");
        chooseHistoryScope(host, fixturePrompt(trial, "over"), true);
        waitForAnswer(host, "COMPACT_OVER_56");
    }
    until([&] { return summary->text() == QStringLiteral("摘要已启用") &&
        answersWith(host, "COMPACT_BELOW_42") == 1 && answersWith(host, "COMPACT_OVER_56") == 1; },
        "authorized compaction did not retain the summary and raw answers");
    if (phase == "auto-compaction-incremental") {
        const auto covered = fixturePrompt(trial, "covered");
        chooseHistoryScope(host, covered, true);
        until([&] {
            return control<QPushButton>(host, "loomAiStop")->isHidden() &&
                control<QPushButton>(host, "loomAiSend")->isEnabled() &&
                control<QPlainTextEdit>(host, "loomAiPrompt")->toPlainText() == covered &&
                control<QLabel>(host, "loomAiStatus")->text().contains(QStringLiteral("超出本机模型"));
        }, "an over-budget fully covered history did not preserve the draft");
    } else if (phase == "auto-compaction-reopen") {
        QEventLoop idle;
        QTimer::singleShot(350, &idle, &QEventLoop::quit);
        idle.exec();
    }
}

}

void exerciseInstalledAutoCompaction(InstalledHost& host, const QString& root, const QString& phase)
{
    const QDir trial(root);
    if (qEnvironmentVariableIsSet("LOOM_AI_AUTHORIZED_HISTORY_TRIAL")) {
        exerciseAuthorizedHistory(host, trial, phase);
        return;
    }
    const auto summary = [&] { return control<QPushButton>(host, "loomAiContextSummary"); };
    if (phase == "auto-compaction-seed") {
        sendFixture(host, trial, "first", "COMPACT_FIRST_73");
        sendFixture(host, trial, "second", "COMPACT_SECOND_18");
        confirmOptIn(host, true);
        sendFixture(host, trial, "below", "COMPACT_BELOW_42");
        verify(summary()->isVisible() && summary()->text() == QStringLiteral("会话摘要"),
            "the under-budget direct turn unexpectedly activated a summary");
        sendFixture(host, trial, "over", "COMPACT_OVER_56");
        until([&] { return summary()->text() == QStringLiteral("摘要已启用"); },
            "installed direct chat did not activate its saved automatic summary");
    } else {
        confirmOptIn(host, false);
        until([&] { return summary()->text() == QStringLiteral("摘要已启用") &&
            answersWith(host, "COMPACT_OVER_56") == 1; },
            "cold installed history did not recover the saved summary and the latest raw turn");
        if (phase == "auto-compaction-reuse")
            sendFixture(host, trial, "follow", "COMPACT_REUSED_94");
        else if (phase == "auto-compaction-cancel")
            cancelCompaction(host, trial);
        else if (phase == "auto-compaction-incremental")
            sendFixture(host, trial, "incremental", "COMPACT_INCREMENTAL_65");
        else {
            QEventLoop idle;
            QTimer::singleShot(350, &idle, &QEventLoop::quit);
            idle.exec();
        }
    }
    verify(answersWith(host, "COMPACT_FIRST_73") == 1 && answersWith(host, "COMPACT_SECOND_18") == 1 &&
        answersWith(host, "COMPACT_BELOW_42") == 1,
        "automatic compaction hid the original answers from the transcript");
}
