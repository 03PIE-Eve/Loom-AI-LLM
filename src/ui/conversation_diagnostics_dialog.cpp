#include "conversation_diagnostics_dialog.hpp"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QVBoxLayout>

namespace loom::ai::ui {

ConversationDiagnosticsDialog::ConversationDiagnosticsDialog(QWidget* parent)
    : QDialog(parent)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setObjectName(QStringLiteral("loomAiConversationDiagnostics"));
    setWindowTitle(tr("会话诊断"));
    resize(640, 440);

    auto* layout = new QVBoxLayout(this);
    scope_ = new QLabel(tr("当前会话的脱敏运行记录和已保存的模型用量。"), this);
    scope_->setWordWrap(true);
    layout->addWidget(scope_);
    status_ = new QLabel(tr("正在读取会话诊断…"), this);
    status_->setObjectName(QStringLiteral("loomAiConversationDiagnosticsStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    preview_ = new QPlainTextEdit(this);
    preview_->setObjectName(QStringLiteral("loomAiConversationDiagnosticsJson"));
    preview_->setAccessibleName(tr("脱敏诊断 JSON"));
    preview_->setReadOnly(true);
    layout->addWidget(preview_, 1);

    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, this);
    save_ = actions->addButton(tr("导出 JSON…"), QDialogButtonBox::ActionRole);
    save_->setObjectName(QStringLiteral("loomAiExportConversationDiagnostics"));
    save_->setEnabled(false);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(save_, &QPushButton::clicked, this, &ConversationDiagnosticsDialog::exportDiagnostic);
}

void ConversationDiagnosticsDialog::setDiagnostic(const QJsonDocument& diagnostic)
{
    json_ = diagnostic.isNull() ? QByteArray{} : diagnostic.toJson(QJsonDocument::Indented);
    preview_->setPlainText(QString::fromUtf8(json_));
    save_->setEnabled(!json_.isEmpty());
    if (diagnostic.object().value(QStringLiteral("truncated")).toBool())
        scope_->setText(tr("显示当前会话最近的脱敏运行记录。更早的运行记录已省略。"));
    status_->setText(json_.isEmpty() ? tr("会话诊断暂不可用。请关闭窗口后重试。") : QString{});
    status_->setVisible(json_.isEmpty());
}

void ConversationDiagnosticsDialog::exportDiagnostic()
{
    if (json_.isEmpty() || !isVisible()) return;
    if (picker_) { picker_->raise(); return; }
    auto* picker = new QFileDialog(this, tr("导出会话诊断"));
    picker_ = picker;
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setObjectName(QStringLiteral("loomAiConversationDiagnosticsPath"));
    picker->setAcceptMode(QFileDialog::AcceptSave);
    picker->setFileMode(QFileDialog::AnyFile);
    picker->setNameFilter(tr("JSON (*.json)"));
    picker->setDefaultSuffix(QStringLiteral("json"));
    picker->selectFile(tr("会话诊断.json"));
    connect(this, &QDialog::finished, picker, &QDialog::reject);
    connect(picker, &QDialog::finished, this, [this, picker] {
        if (picker_ == picker) picker_.clear();
    });
    connect(picker, &QFileDialog::fileSelected, this, [this, picker](const QString& path) {
        if (!isVisible() || picker_ != picker || json_.isEmpty()) return;
        QSaveFile file(path);
        const bool saved = QFileInfo(path).isAbsolute() && file.open(QIODevice::WriteOnly)
            && file.write(json_) == json_.size() && file.commit();
        status_->setText(saved ? tr("会话诊断已导出。") : tr("导出失败。请选择可写的位置后重试。"));
        status_->show();
    });
    picker->open();
}

} // namespace loom::ai::ui
