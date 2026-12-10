#include "installed_auto_title.hpp"
#include "installed_chat.hpp"

#include <QAction>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QTreeWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStringList>

namespace {
void checkTitleOption(InstalledHost& host, bool expected, bool change = false)
{
    until([&] { return control<QPlainTextEdit>(host, "loomAiPrompt")->isEnabled(); },
          "the installed title fixture did not finish opening its history");
    control<QPushButton>(host, "loomAiModel")->click();
    auto* option = control<QCheckBox>(host, "loomAiAutoTitle");
    verify(option->isVisible() && option->isEnabled() && option->isChecked() == expected,
           "automatic title setting did not reflect the local model route");
    auto* actions = control<QDialogButtonBox>(host, "loomAiModelActions");
    if (change) {
        option->click();
        actions->button(QDialogButtonBox::Save)->click();
    } else {
        actions->button(QDialogButtonBox::Cancel)->click();
    }
}

QString title(const InstalledHost& host)
{
    return control<QLabel>(host, "loomAiTitle")->text();
}

void expectTitle(const InstalledHost& host, const QString& expected)
{
    until([&] { return title(host) == expected; }, "the active conversation did not show the expected title");
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    verify(sessions->currentItem() && sessions->currentItem()->data(0, Qt::UserRole + 1).toString() == expected,
           "the session list did not reflect the active title");
}

void renameActiveConversation(InstalledHost& host, const QString& name)
{
    auto* list = control<QTreeWidget>(host, "loomAiSessions");
    verify(list->currentItem() != nullptr, "the active session is missing from the catalog");
    const auto point = list->visualItemRect(list->currentItem()).center();
    verify(QMetaObject::invokeMethod(list, "customContextMenuRequested", Qt::DirectConnection, Q_ARG(QPoint, point)),
           "could not open the active session context menu");
    auto* action = host.chat()->findChild<QAction*>("loomAiRename");
    verify(action != nullptr, "the session catalog did not offer Rename");
    const QPointer<QMenu> menu(qobject_cast<QMenu*>(action->parent()));
    action->trigger();
    if (menu) menu->close();
    auto* dialog = control<QInputDialog>(host, "loomAiRenameDialog");
    dialog->setTextValue(name);
    dialog->accept();
    expectTitle(host, name);
}

void waitForAnswer(InstalledHost& host, const QString& answer)
{
    until([&] {
        return answersWith(host, answer) == 1 && control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "installed chat did not settle the controlled title test answer");
}

QJsonDocument readFixture(const QDir& trial, const QString& name)
{
    QFile fixture(trial.filePath(name));
    verify(fixture.open(QIODevice::ReadOnly), "could not open the title fixture");
    const auto document = QJsonDocument::fromJson(fixture.readAll());
    verify(!document.isNull(), "invalid title fixture");
    return document;
}

void markReleased(const QDir& trial, const QString& event)
{
    QFile release(trial.filePath(event + "-release"));
    verify(release.open(QIODevice::WriteOnly) && release.write("ready") == 5 && release.flush(),
           "could not release the held model response");
}

void seedOffline(InstalledHost& host, const QDir& trial, const QJsonObject& fixture)
{
    const auto question = [&fixture](const char* name) {
        return fixture.value(name).toObject().value("prompt").toString();
    };
    const auto answer = [&fixture](const char* name) {
        return fixture.value(name).toObject().value("answer").toString();
    };
    const auto expected = [&fixture](const char* name) {
        return fixture.value(name).toObject().value("expectedTitle").toString();
    };
    const auto ask = [&](const char* name) {
        submit(host, question(name));
        waitForAnswer(host, answer(name));
    };
    auto* newSession = control<QPushButton>(host, "loomAiNew");

    checkTitleOption(host, false);
    ask("default");
    expectTitle(host, expected("default"));
    checkTitleOption(host, false, true);
    newSession->click();
    auto* prompt = control<QPlainTextEdit>(host, "loomAiPrompt");
    prompt->setPlainText(question("enabled"));
    chooseMaterial(host, trial.filePath(fixture.value("materialFile").toString()));
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    verify(consent->isVisible() && !consent->isChecked(), "title fixture did not require attachment authorization");
    consent->click();
    submit(host, question("enabled"));
    waitForAnswer(host, answer("enabled"));
    expectTitle(host, expected("enabled"));

    submit(host, question("followup"));
    until([&] {
        auto* omit = host.chat()->findChild<QPushButton*>("loomAiOmitHistory");
        return omit && omit->isVisible() && omit->isEnabled();
    }, "the follow-up did not request the scope of attachment history");
    control<QPushButton>(host, "loomAiOmitHistory")->click();
    waitForAnswer(host, answer("followup"));
    expectTitle(host, expected("enabled"));

    newSession->click();
    ask("invalid");
    until([&] { return QFile::exists(trial.filePath("invalid-title-finished")); },
          "the malformed title response was not delivered");
    expectTitle(host, expected("invalid"));

    newSession->click();
    ask("race");
    until([&] { return QFile::exists(trial.filePath("race-title-held")); },
          "the title request did not reach the held response");
    renameActiveConversation(host, expected("race"));
    markReleased(trial, "race-title");
    until([&] { return QFile::exists(trial.filePath("race-title-finished")); },
          "the held title response was not released");

    newSession->click();
    submit(host, question("canceled"));
    auto* stop = control<QPushButton>(host, "loomAiStop");
    until([&] { return QFile::exists(trial.filePath("canceled-chat-held")) && stop->isVisible(); },
          "the first answer did not reach the controlled cancellation");
    stop->click();
    until([&] { return stop->isHidden(); }, "canceling the first answer did not settle the turn");
    markReleased(trial, "canceled-chat");
    expectTitle(host, expected("canceled"));

    checkTitleOption(host, true, true);
    newSession->click();
    ask("disabled");
    expectTitle(host, expected("disabled"));
}
}

void exerciseInstalledAutoTitle(InstalledHost& host, const QString& root, const QString& phase)
{
    const QDir trial(root);
    if (phase == "auto-title-reopen") {
        auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
        const auto expected = readFixture(trial, "expected-titles.json").array();
        until([&] { return sessions->topLevelItemCount() == expected.size(); }, "cold start did not restore the title catalog");
        QStringList actual;
        for (int row = 0; row < sessions->topLevelItemCount(); ++row) {
            sessions->setCurrentItem(sessions->topLevelItem(row));
            const auto saved = sessions->topLevelItem(row)->data(0, Qt::UserRole + 1).toString();
            expectTitle(host, saved);
            actual.append(saved);
        }
        QStringList wanted;
        for (const auto& value : expected) wanted.append(value.toString());
        wanted.sort();
        actual.sort();
        verify(actual == wanted, "cold start did not preserve generated, fallback and manual titles");
        return;
    }
    const auto fixture = readFixture(trial, "title-fixture.json").object();
    if (phase == "auto-title-live") {
        checkTitleOption(host, false, true);
        const auto prompt = fixture.value("prompt").toString();
        submit(host, prompt);
        until([&] {
            return control<QPushButton>(host, "loomAiStop")->isHidden() &&
                !title(host).isEmpty() && title(host) != QStringLiteral("新会话") && title(host) != prompt;
        }, "the installed local model did not generate a distinct first-turn title", 75000);
        return;
    }
    verify(phase == "auto-title-seed", "unexpected title fixture phase");
    seedOffline(host, trial, fixture);
}
