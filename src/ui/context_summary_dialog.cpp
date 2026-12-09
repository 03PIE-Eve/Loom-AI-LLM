#include "context_summary_dialog.hpp"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

namespace loom::ai::ui {

ContextSummaryDialog::ContextSummaryDialog(const QString& dialogId, QVector<loom_ai::ContextSummaryTurn> turns,
    const QUrl& endpoint, const QString& model, const QString& activeText, bool canGenerate, QWidget* parent)
    : QDialog(parent), id(dialogId), turns_(std::move(turns)), tabs_(new QTabWidget(this)), end_(new QComboBox(this)),
      source_(new QPlainTextEdit(this)), preview_(new QPlainTextEdit(this)), status_(new QLabel(this))
{
    setObjectName("loomAiSummaryDialog");
    setWindowTitle(tr("会话摘要"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(680, 460);
    auto* box = new QVBoxLayout(this);
    auto* fields = new QFormLayout;
    if (canGenerate) {
        auto* target = new QLabel(model + QStringLiteral(" · ") + endpoint.toString(), this);
        target->setObjectName("loomAiSummaryTarget");
        target->setTextFormat(Qt::PlainText);
        target->setWordWrap(true);
        fields->addRow(tr("接收模型"), target);
    }
    end_->setObjectName("loomAiSummaryEnd");
    end_->setPlaceholderText(tr("选择最后一轮"));
    for (int i = 0; i < turns_.size(); ++i) {
        const auto& turn = turns_[i];
        end_->addItem(tr("第 %1 轮 · ").arg(i + 1) + turn.prompt.left(100).simplified(), turn.runId);
    }
    if (canGenerate) fields->addRow(tr("从首轮到"), end_);
    else end_->hide();
    box->addLayout(fields);
    source_->setObjectName("loomAiSummarySource");
    source_->setReadOnly(true);
    preview_->setObjectName("loomAiSummaryPreview");
    preview_->setReadOnly(true);
    if (canGenerate) tabs_->addTab(source_, tr("将发送的问答"));
    else source_->hide();
    preview_->hide();
    if (!activeText.isEmpty()) {
        auto* active = new QPlainTextEdit(activeText, this);
        active->setReadOnly(true);
        active->setObjectName("loomAiSavedSummary");
        tabs_->addTab(active, tr("已保存的摘要"));
    }
    box->addWidget(tabs_, 1);
    status_->setObjectName("loomAiSummaryStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    box->addWidget(status_);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    if (!activeText.isEmpty()) {
        restore_ = actions->addButton(tr("恢复完整历史"), QDialogButtonBox::ActionRole);
        restore_->setObjectName("loomAiRestoreFullHistory");
        connect(restore_, &QPushButton::clicked, this, &ContextSummaryDialog::restore);
    }
    generate_ = new QPushButton(tr("发送所选问答并生成"), this);
    if (canGenerate) actions->addButton(generate_, QDialogButtonBox::ActionRole);
    generate_->setObjectName("loomAiSummaryGenerate");
    if (!canGenerate) generate_->hide();
    apply_ = actions->addButton(tr("应用此摘要"), QDialogButtonBox::ActionRole);
    apply_->setObjectName("loomAiSummaryApply");
    apply_->hide();
    box->addWidget(actions);
    for (auto* button : actions->findChildren<QPushButton*>()) button->setAutoDefault(false);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(end_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ContextSummaryDialog::showSource);
    end_->setCurrentIndex(turns_.size() >= 2 ? turns_.size() - 2 : -1);
    showSource(end_->currentIndex());
    connect(generate_, &QPushButton::clicked, this, [this, canGenerate] {
        if (!canGenerate || stage_ != Stage::Choose || end_->currentIndex() < 0) return;
        stage_ = Stage::Generating;
        end_->setEnabled(false);
        generate_->setEnabled(false);
        if (restore_) restore_->setEnabled(false);
        status_->setText(tr("正在生成摘要…"));
        emit generate(end_->currentData().toString());
    });
    connect(apply_, &QPushButton::clicked, this, [this] {
        if (stage_ != Stage::Preview) return;
        stage_ = Stage::Applying;
        apply_->setEnabled(false);
        status_->setText(tr("正在保存…"));
        emit apply();
    });
}

bool ContextSummaryDialog::matches(const QVector<Message>& messages) const
{
    QString prompt;
    int count = 0;
    for (const auto& row : messages) {
        if (row.kind == Message::Kind::User) prompt = row.text;
        if (row.kind != Message::Kind::Assistant || row.runId.isEmpty()) continue;
        if (count == turns_.size()) return false;
        const auto& turn = turns_[count++];
        if (turn.runId != row.runId || turn.prompt != prompt || turn.answer != row.text) return false;
    }
    return count == turns_.size();
}

void ContextSummaryDialog::showSource(int index)
{
    QString text;
    for (int i = 0; i <= index; ++i) {
        if (i) text += QStringLiteral("\n\n");
        text += tr("第 %1 轮 · 提问\n").arg(i + 1) + turns_[i].prompt + tr("\n\n回答\n") + turns_[i].answer;
    }
    source_->setPlainText(text);
    generate_->setEnabled(index >= 0);
}

void ContextSummaryDialog::receive(const QString& preview, const QString& error)
{
    if (stage_ != Stage::Generating && stage_ != Stage::Applying) return;
    if (!error.isEmpty() || preview.trimmed().isEmpty()) {
        status_->setText(error.isEmpty() ? tr("模型未返回摘要。") : error);
        if (stage_ == Stage::Applying) {
            stage_ = Stage::Preview;
            apply_->setEnabled(true);
        } else {
            stage_ = Stage::Choose;
            end_->setEnabled(true);
            generate_->setEnabled(end_->currentIndex() >= 0);
            if (restore_) restore_->setEnabled(true);
        }
        return;
    }
    if (stage_ != Stage::Generating) return;
    stage_ = Stage::Preview;
    status_->clear();
    generate_->hide();
    preview_->setPlainText(preview);
    tabs_->addTab(preview_, tr("摘要预览"));
    tabs_->setCurrentWidget(preview_);
    apply_->show();
}

WorkbenchView::~WorkbenchView()
{
    removeWorkspaceBrowser();
    disconnect(fileBrowser_, &WorkspaceBrowser::directorySelectionChanged, this, &WorkbenchView::updateControls);
    retireContextSummary();
}

void WorkbenchView::setContextSummaryState(bool canGenerate, bool stored, bool matchesRoute)
{
    summaryCanGenerate_ = canGenerate;
    summaryStored_ = stored;
    summaryButton_->setVisible(canGenerate || stored);
    summaryButton_->setText(stored ? (matchesRoute ? tr("摘要已启用") : tr("已保存摘要")) : tr("会话摘要"));
    summaryButton_->setToolTip(stored && !matchesRoute ? tr("当前模型使用完整历史") : tr("查看会话上下文摘要"));
}

void WorkbenchView::openContextSummary(const QString& dialogId, const QString& conversationId,
    const QVector<loom_ai::ContextSummaryTurn>& turns, const QUrl& endpoint, const QString& model, const QString& activeText)
{
    if (dialogId.isEmpty()) return;
    if (summaryDialog_ && summaryDialog_->id == dialogId) { summaryDialog_->raise(); return; }
    const bool staleRoute = summaryCanGenerate_ && (modelSettings_.provider != "vllm" || modelSettings_.model != model
        || QUrl(modelSettings_.endpoint, QUrl::StrictMode) != endpoint);
    if (activeId_ != conversationId || (!summaryCanGenerate_ && !summaryStored_) || staleRoute) {
        emit contextSummaryCancelRequested(dialogId);
        return;
    }
    retireContextSummary();
    auto* dialog = new ContextSummaryDialog(dialogId, turns, endpoint, model, activeText, summaryCanGenerate_, this);
    summaryDialog_ = dialog;
    connect(dialog, &ContextSummaryDialog::generate, this, [this, dialogId](const QString& end) {
        emit contextSummaryGenerateRequested(dialogId, end);
    });
    connect(dialog, &ContextSummaryDialog::apply, this, [this, dialogId] { emit contextSummaryApplyRequested(dialogId); });
    connect(dialog, &ContextSummaryDialog::restore, this, [this, conversationId, dialog] {
        dialog->reject();
        emit fullHistoryRequested(conversationId);
    });
    connect(dialog, &QDialog::finished, this, [this, dialog, dialogId] {
        if (summaryDialog_ != dialog) return;
        summaryDialog_.clear();
        emit contextSummaryCancelRequested(dialogId);
    });
    if (summaryCanGenerate_ && !dialog->matches(messages_)) {
        summaryDialog_.clear();
        dialog->deleteLater();
        emit contextSummaryCancelRequested(dialogId);
        return;
    }
    dialog->open();
}

void WorkbenchView::setContextSummaryResult(const QString& dialogId, const QString& preview, const QString& error)
{
    if (summaryDialog_ && summaryDialog_->id == dialogId) summaryDialog_->receive(preview, error);
}

void WorkbenchView::closeContextSummary(const QString& dialogId)
{
    if (!summaryDialog_ || summaryDialog_->id != dialogId) return;
    auto* dialog = summaryDialog_.data();
    summaryDialog_.clear();
    dialog->accept();
}

void WorkbenchView::retireContextSummary()
{
    if (summaryDialog_) summaryDialog_->reject();
}

void WorkbenchView::validateContextSummarySource()
{
    if (summaryDialog_ && !summaryDialog_->matches(messages_)) retireContextSummary();
}
} // namespace loom::ai::ui
