#include "installed_user_question.hpp"
#include "installed_chat.hpp"

#include <QAbstractButton>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
const auto agent = QStringLiteral("org.loom.ai.agent");
const auto answer = QStringLiteral("Quiet fixture completed exactly once.");
const auto direct = QStringLiteral("Direct question fixture response.");

struct Session {
    QString conversation, workspace, input, firstQuestion;
};

const Session respond{"question-respond", "question-workspace-a", "Configure the QUIET-FIXTURE report.", "Which report format?"};
const Session cancel{"question-cancel", "question-workspace-b", "Configure the STOP-FIXTURE report.", "Which pending report format?"};
const Session standalone{"question-direct", "question-workspace-a", "Answer the DIRECT-FIXTURE question.", {}};

void chooseSession(const InstalledHost& host, const Session& session)
{
    auto* workspace = control<QComboBox>(host, "loomAiWorkspace");
    until([&] { return workspace->findData(session.workspace) >= 0; }, "the question fixture workspace did not load");
    if (workspace->currentData().toString() != session.workspace) {
        const int index = workspace->findData(session.workspace);
        workspace->setCurrentIndex(index);
        verify(QMetaObject::invokeMethod(workspace, "activated", Qt::DirectConnection, Q_ARG(int, index)),
               "question fixture could not activate the workgroup");
    }
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    QTreeWidgetItem* row = nullptr;
    until([&] {
        for (QTreeWidgetItemIterator item(tree); *item; ++item) {
            if ((*item)->data(0, Qt::UserRole).toString() == session.conversation &&
                (*item)->data(0, Qt::UserRole + 4).toString() == session.workspace) {
                row = *item;
                return true;
            }
        }
        return false;
    }, "the question fixture conversation was absent from its actual workspace");
    tree->setCurrentItem(row);
}

QWidget* questionCard(const InstalledHost& host, const QString& firstQuestion)
{
    for (auto* panel : host.chat()->findChildren<QWidget*>("loomAiUserQuestion")) {
        auto* prompt = panel->findChild<QLabel*>("loomAiQuestionPrompt");
        if (panel->isVisible() && prompt && prompt->text() == firstQuestion) return panel;
    }
    return nullptr;
}

QPushButton* activeButton(QWidget* panel, const char* name)
{
    auto* button = panel ? panel->findChild<QPushButton*>(name) : nullptr;
    return button && button->isVisible() && button->isEnabled() ? button : nullptr;
}

QWidget* waitForQuestion(const InstalledHost& host, const Session& session, bool actionable)
{
    QWidget* panel = nullptr;
    until([&] {
        panel = questionCard(host, session.firstQuestion);
        return panel && bool(activeButton(panel, "loomAiSubmitQuestion")) == actionable;
    }, "the scoped question card or its expected controls did not appear");
    return panel;
}

void startQuestion(InstalledHost& host, const Session& session)
{
    chooseSession(host, session);
    auto* mode = control<QComboBox>(host, "loomAiMode");
    until([&] { return mode->isEnabled() && mode->count() > 1; }, "only LLM and Agent should expose the question preset");
    mode->setCurrentIndex(1);
    auto* presets = control<QComboBox>(host, "loomAiAgentPreset");
    until([&] { return presets->isVisible() && presets->findData(QStringLiteral("user-question")) >= 0; },
          "the user-question preset did not load");
    control<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(session.input);
    auto* send = control<QPushButton>(host, "loomAiSend");
    until([&] { return send->isEnabled(); }, "the question conversation did not finish loading");
    const auto index = presets->findData(QStringLiteral("user-question"));
    verify(index >= 0, "the question preset disappeared after loading history");
    presets->setCurrentIndex(index);
    verify(QMetaObject::invokeMethod(presets, "activated", Qt::DirectConnection, Q_ARG(int, index)),
           "the user-question preset could not be selected");
    send->click();
    waitForQuestion(host, session, true);
}

void chooseOption(const InstalledHost& host, const QString& id)
{
    QAbstractButton* option = nullptr;
    until([&] {
        for (auto* item : host.chat()->findChildren<QAbstractButton*>("loomAiQuestionOption")) {
            if (item->isVisible() && item->isEnabled() && item->property("optionId").toString() == id) {
                option = item;
                return true;
            }
        }
        return false;
    }, "an offered option was unavailable after the question page changed");
    option->click();
}

void lateClick(const QPointer<QPushButton>& button)
{
    if (!button) return;
    verify(!button->isVisible(), "an old question action stayed visible in a different workspace");
    verify(QMetaObject::invokeMethod(button, "clicked", Qt::DirectConnection, Q_ARG(bool, false)),
           "could not inject an obsolete question action");
}

void resolveQuestions(InstalledHost& host, const QDir& evidence)
{
    chooseSession(host, respond);
    auto* panel = waitForQuestion(host, respond, true);
    const QPointer<QPushButton> staleCancel = activeButton(panel, "loomAiCancelQuestion");
    verify(bool(staleCancel), "the restored batch cannot be cancelled");

    chooseSession(host, cancel);
    panel = waitForQuestion(host, cancel, true);
    lateClick(staleCancel);
    auto* cancelAction = activeButton(panel, "loomAiCancelQuestion");
    verify(bool(cancelAction), "the second question has no cancellation action");
    cancelAction->click();
    waitForQuestion(host, cancel, false);

    chooseSession(host, respond);
    waitForQuestion(host, respond, true);
    chooseOption(host, "2");
    chooseOption(host, "2");
    chooseOption(host, "1");
    control<QPlainTextEdit>(host, "loomAiQuestionCustomText")->setPlainText("Add a reproducible appendix.");
    control<QPushButton>(host, "loomAiQuestionNext")->click();
    control<QPushButton>(host, "loomAiQuestionSkip")->click();
    const QPointer<QPushButton> submitted = control<QPushButton>(host, "loomAiSubmitQuestion");
    submitted->click();
    if (submitted) QMetaObject::invokeMethod(submitted, "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    until([&] { return answersWith(host, answer) == 1; }, "the cold answer did not complete its original Run");
    control<QPushButton>(host, "loomAiQuestionPrevious")->click();
    control<QPushButton>(host, "loomAiQuestionPrevious")->click();
    waitForQuestion(host, respond, false);
    host.capture(evidence.filePath("user-question-readonly.png"));

    host.setEnabled(agent, false);
    auto* mode = control<QComboBox>(host, "loomAiMode");
    until([&] { return !mode->isEnabled() && mode->currentIndex() == 0; }, "direct Q&A did not return after disabling Agent");
    chooseSession(host, standalone);
    submit(host, standalone.input);
    until([&] { return answersWith(host, direct) == 1; }, "the independently installed LLM could not answer directly");
}
}

void exerciseInstalledUserQuestion(InstalledHost& host, const QString& phase, const QString& evidence)
{
    if (phase == "user-question-draft") {
        startQuestion(host, respond);
        host.capture(QDir(evidence).filePath("user-question-pending.png"));
        startQuestion(host, cancel);
    } else if (phase == "user-question-resolve") {
        resolveQuestions(host, QDir(evidence));
    } else {
        verify(phase == "user-question-reopen", "unexpected installed question phase");
        chooseSession(host, respond);
        until([&] { return answersWith(host, answer) == 1; }, "cold reload lost the resumed answer");
        waitForQuestion(host, respond, false);
        chooseSession(host, cancel);
        waitForQuestion(host, cancel, false);
        chooseSession(host, standalone);
        until([&] { return answersWith(host, direct) == 1; }, "cold reload lost direct Q&A history");
    }
}
