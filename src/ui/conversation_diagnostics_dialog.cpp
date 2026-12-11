#include "conversation_diagnostics_dialog.hpp"

#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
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
    auto* runControls = new QHBoxLayout;
    run_ = new QComboBox(this);
    run_->setObjectName(QStringLiteral("loomAiDiagnosticRun"));
    run_->setAccessibleName(tr("选择诊断运行"));
    run_->setEnabled(false);
    runControls->addWidget(run_);
    runCode_ = new QLabel(this);
    runCode_->setObjectName(QStringLiteral("loomAiDiagnosticRunCode"));
    runCode_->setAccessibleName(tr("运行关联码"));
    runCode_->setTextFormat(Qt::PlainText);
    runControls->addWidget(runCode_, 1);
    copyCode_ = new QPushButton(tr("复制关联码"), this);
    copyCode_->setObjectName(QStringLiteral("loomAiCopyDiagnosticRunCode"));
    copyCode_->setEnabled(false);
    runControls->addWidget(copyCode_);
    layout->addLayout(runControls);
    runHint_ = new QLabel(this);
    runHint_->setWordWrap(true);
    runHint_->hide();
    layout->addWidget(runHint_);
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
    connect(run_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ConversationDiagnosticsDialog::updateRunCode);
    connect(copyCode_, &QPushButton::clicked, this, [this] {
        if (!isVisible() || !copyCode_->isEnabled()) return;
        const auto code = selectedRunCode();
        if (code.isEmpty()) return;
        QGuiApplication::clipboard()->setText(code);
        status_->setText(tr("已复制关联码。"));
        status_->show();
    });
}

void ConversationDiagnosticsDialog::setDiagnostic(const QJsonDocument& diagnostic, const QVector<QString>& codes)
{
    const auto runs = diagnostic.object().value(QStringLiteral("runs")).toArray();
    codes_ = codes.size() == runs.size() ? codes : QVector<QString>{};
    {
        const QSignalBlocker blockRunSelection(run_);
        run_->clear();
        for (int i = 0; i < runs.size(); ++i) run_->addItem(tr("运行 %1").arg(i + 1), i + 1);
    }
    run_->setEnabled(run_->count() > 0);
    updateRunCode();
    json_ = diagnostic.isNull() ? QByteArray{} : diagnostic.toJson(QJsonDocument::Indented);
    preview_->setPlainText(QString::fromUtf8(json_));
    save_->setEnabled(!json_.isEmpty());
    if (diagnostic.object().value(QStringLiteral("truncated")).toBool())
        scope_->setText(tr("显示当前会话最近的脱敏运行记录。更早的运行记录已省略。"));
    status_->setText(json_.isEmpty() ? tr("会话诊断暂不可用。请关闭窗口后重试。") : QString{});
    status_->setVisible(json_.isEmpty());
}

QString ConversationDiagnosticsDialog::selectedRunCode() const
{
    return codes_.value(run_->currentData().toInt() - 1);
}

void ConversationDiagnosticsDialog::updateRunCode()
{
    const auto code = selectedRunCode();
    runCode_->setText(code);
    copyCode_->setEnabled(!code.isEmpty());
    runHint_->setText(code.isEmpty() ? tr("这条运行记录没有关联码。") :
        tr("复制关联码并关闭会话诊断和统计后，按 Ctrl+J 打开输出，在 ai-diagnostics 通道的筛选框中粘贴。查看历史输出时，先选择对应的工作台运行。"));
    runHint_->setVisible(run_->currentIndex() >= 0);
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
