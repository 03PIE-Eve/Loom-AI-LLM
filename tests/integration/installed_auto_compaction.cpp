#include "installed_auto_compaction.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>

namespace {

void confirmOptIn(InstalledHost& host, bool enable, bool image = false)
{
    control<QPushButton>(host, "loomAiModel")->click();
    auto* dialog = control<QDialog>(host, "loomAiModelSettings");
    auto* toggle = dialog->findChild<QCheckBox*>("loomAiAutoCompactContext");
    auto* actions = dialog->findChild<QDialogButtonBox*>("loomAiModelActions");
    verify(toggle && toggle->isEnabled() && toggle->isChecked() != enable && actions,
        "installed model settings did not expose the expected route-scoped opt-in");
    if (image) {
        auto* option = dialog->findChild<QCheckBox*>("loomAiEnableImageInput");
        verify(option && option->isEnabled() && option->isChecked() != enable,
            "installed image capability was not scoped to the configured model route");
        if (enable) option->click();
    }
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

void selectCurrentAttachment(InstalledHost& host, const QDir& trial, const QString& name, bool image)
{
    const auto path = trial.filePath(name);
    if (image) {
        auto* add = control<QPushButton>(host, "loomAiAddImage");
        verify(add->isVisible() && add->isEnabled(), "current PNG selection was unavailable");
        add->click();
        auto* picker = control<QFileDialog>(host, "loomAiImagePicker");
        verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
            "could not select the current PNG");
        picker->reject();
    } else {
        chooseMaterial(host, path);
    }
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    auto* send = control<QPushButton>(host, "loomAiSend");
    verify(consent->isVisible() && !consent->isChecked() && !send->isEnabled() &&
        consent->text().contains(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT")),
        "an untouched attachment must wait for explicit approval to the configured route");
    send->click();
    consent->click();
    verify(consent->isChecked(), "the current attachment was not explicitly approved");
}

void exerciseCurrentAttachment(InstalledHost& host, const QDir& trial, const QString& phase, bool image)
{
    if (phase == "auto-compaction-seed") {
        sendFixture(host, trial, "first", "COMPACT_FIRST_73");
        sendFixture(host, trial, "second", "COMPACT_SECOND_18");
        sendFixture(host, trial, "below", "COMPACT_BELOW_42");
        confirmOptIn(host, true, image);
        return;
    }
    confirmOptIn(host, false, image);
    const auto name = image ? QStringLiteral("approved-current-swatch.png") : QStringLiteral("approved-current-note.txt");
    auto* summary = control<QPushButton>(host, "loomAiContextSummary");
    auto* draft = control<QPlainTextEdit>(host, "loomAiPrompt");
    auto* attachment = control<QLabel>(host, "loomAiMaterial");
    auto* send = control<QPushButton>(host, "loomAiSend");
    auto* stop = control<QPushButton>(host, "loomAiStop");
    const auto draftIsRetained = [&](const QString& text) {
        return send->isEnabled() && stop->isHidden() && draft->toPlainText() == text && attachment->isVisible() &&
            attachment->text().contains(name) && control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isChecked();
    };
    if (phase == "auto-compaction-reuse") {
        const auto prompt = fixturePrompt(trial, "over");
        draft->setPlainText(prompt);
        selectCurrentAttachment(host, trial, name, image);
        requestHistoryScope(host, prompt)->reject();
        until([&] { return draftIsRetained(prompt); }, "dismissing history consent changed the approved attachment draft");
        chooseHistoryScope(host, prompt, true);
        waitForAnswer(host, "COMPACT_OVER_56");
        until([&] { return summary->text() == QStringLiteral("摘要已启用"); },
            "the attached current turn did not retain its new history summary");
        return;
    }
    verify(phase == "auto-compaction-incremental", "unsupported current attachment fixture phase");
    until([&] { return summary->text() == QStringLiteral("摘要已启用") && answersWith(host, "COMPACT_OVER_56") == 1; },
        "cold history did not recover the summary and the attached answer");
    const auto unsupported = fixturePrompt(trial, "cancel");
    draft->setPlainText(unsupported);
    selectCurrentAttachment(host, trial, name, image);
    chooseHistoryScope(host, unsupported, false);
    until([&] {
        return draftIsRetained(unsupported) &&
            control<QLabel>(host, "loomAiStatus")->text().contains(QStringLiteral("无法统计"));
    }, "the unavailable tokenizer should leave the exact attachment draft ready to retry");
    chooseHistoryScope(host, fixturePrompt(trial, "follow"), false);
    waitForAnswer(host, "COMPACT_REUSED_94");
}

}

void exerciseInstalledAutoCompaction(InstalledHost& host, const QString& root, const QString& phase)
{
    const QDir trial(root);
    const auto current = qEnvironmentVariable("LOOM_AI_CURRENT_ATTACHMENT_TRIAL");
    if (!current.isEmpty()) {
        verify(current == "image" || current == "material", "unknown current attachment fixture");
        exerciseCurrentAttachment(host, trial, phase, current == "image");
        return;
    }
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
