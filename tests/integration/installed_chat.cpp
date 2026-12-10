#include "installed_chat.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBrowser>

int answersWith(const InstalledHost& host, const QString& text, Qt::CaseSensitivity match)
{
    if (!host.chat()) return 0;
    int count = 0;
    for (const auto* browser : host.chat()->findChildren<QTextBrowser*>()) {
        if (browser->toPlainText().contains(text, match)) ++count;
    }
    return count;
}

void submit(InstalledHost& host, const QString& text, bool enhanced)
{
    auto* mode = control<QComboBox>(host, "loomAiMode");
    verify(!enhanced || mode->isEnabled(), "Agent requested without a ready service");
    mode->setCurrentIndex(enhanced ? 1 : 0);
    control<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(text);
    auto* send = control<QPushButton>(host, "loomAiSend");
    until([&] { return send->isEnabled(); }, "submit should be available for the selected input");
    send->click();
}

QPushButton* reportForAnswer(const InstalledHost& host, const QString& text)
{
    for (auto* answer : host.chat()->findChildren<QTextBrowser*>()) {
        if (answer->toPlainText().contains(text, Qt::CaseInsensitive))
            return answer->parentWidget()->findChild<QPushButton*>("loomAiReport");
    }
    return nullptr;
}

void chooseMaterial(InstalledHost& host, const QString& path)
{
    control<QPushButton>(host, "loomAiAddMaterial")->click();
    auto* picker = host.chat()->findChild<QFileDialog*>();
    verify(picker != nullptr, "material selection should open the owned file dialog");
    verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
        "test could not select its controlled material file");
    picker->reject();
}
