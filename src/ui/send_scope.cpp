#include "send_scope.hpp"
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace loom::ai::ui {
void askSendScope(QWidget* page, QObject* receiver, SendScope scope, const QString& text,
                  std::function<void(std::optional<bool>)> decision)
{
    if (!page) { decision(std::nullopt); return; }
    const bool history = scope == SendScope::ConversationHistory;
    const bool search = scope == SendScope::WorkspaceSearch;
    auto* dialog = new QDialog(page);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(search ? "loomAiWorkspaceSearchConsent" : history ? "loomAiHistoryConsent" : "loomAiRetryConsent");
    dialog->setWindowTitle(search ? QObject::tr("确认本轮工作区检索") : history ? QObject::tr("本轮历史范围") : QObject::tr("确认重试范围"));
    auto* layout = new QVBoxLayout(dialog);
    auto* question = new QLabel(text, dialog);
    question->setTextFormat(Qt::PlainText);
    question->setWordWrap(true);
    layout->addWidget(question);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* include = buttons->addButton(search ? QObject::tr("确认范围并发送") : history ? QObject::tr("包含这段历史") : QObject::tr("按原范围重试"), QDialogButtonBox::YesRole);
    include->setObjectName(search ? "loomAiConfirmWorkspaceSearch" : history ? "loomAiIncludeHistory" : "loomAiConfirmRetry");
    enum { OmitHistory = 2 };
    if (history) {
        auto* omit = buttons->addButton(QObject::tr("仅发本轮输入"), QDialogButtonBox::NoRole);
        omit->setObjectName("loomAiOmitHistory");
        omit->setDefault(true);
        QObject::connect(omit, &QPushButton::clicked, dialog, [dialog] { dialog->done(OmitHistory); });
    } else {
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    }
    layout->addWidget(buttons);
    QObject::connect(include, &QPushButton::clicked, dialog, &QDialog::accept);
    QObject::connect(buttons->button(QDialogButtonBox::Cancel), &QPushButton::clicked, dialog, &QDialog::reject);
    QObject::connect(dialog, &QDialog::finished, receiver, [decision = std::move(decision)](int result) {
        if (result == QDialog::Accepted) decision(true);
        else if (result == OmitHistory) decision(false);
        else decision(std::nullopt);
    });
    dialog->open();
}
}
