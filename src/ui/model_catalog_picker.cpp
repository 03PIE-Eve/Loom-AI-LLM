#include "model_catalog_picker.hpp"
#include "model_catalog.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QThread>
#include <QVBoxLayout>
#include <memory>

namespace loom::ai::ui {

ModelCatalogPicker::ModelCatalogPicker(const QString& model, Credential credential, QWidget* parent)
    : QWidget(parent), credential_(std::move(credential)), choices_(new QComboBox(this)),
      refresh_(new QPushButton(tr("刷新列表"), this)), status_(new QLabel(this))
{
    auto* box = new QVBoxLayout(this);
    box->setContentsMargins(0, 0, 0, 0);
    auto* row = new QHBoxLayout;
    choices_->setObjectName("loomAiModelChoices");
    choices_->setEditable(true);
    choices_->setInsertPolicy(QComboBox::NoInsert);
    choices_->setCompleter(nullptr);
    editor()->setObjectName("loomAiModelId");
    editor()->setText(model);
    refresh_->setObjectName("loomAiModelRefresh");
    status_->setObjectName("loomAiModelCatalogStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->hide();
    row->addWidget(choices_, 1);
    row->addWidget(refresh_);
    box->addLayout(row);
    box->addWidget(status_);
    connect(refresh_, &QPushButton::clicked, this, &ModelCatalogPicker::refresh);
}

ModelCatalogPicker::~ModelCatalogPicker()
{
    if (!thread_) return;
    thread_->requestInterruption();
    thread_->wait();
}

QLineEdit* ModelCatalogPicker::editor() const { return choices_->lineEdit(); }

void ModelCatalogPicker::setSource(bool enabled, const QUrl& endpoint)
{
    if (enabled == active_ && endpoint == endpoint_) return;
    active_ = enabled;
    endpoint_ = endpoint;
    setEnabled(enabled);
    invalidate();
}

void ModelCatalogPicker::setChoices(const QStringList& values)
{
    const auto typed = editor()->text();
    const int cursor = editor()->cursorPosition();
    const QSignalBlocker block(choices_);
    choices_->clear();
    choices_->addItems(values);
    choices_->setCurrentIndex(-1);
    editor()->setText(typed);
    editor()->setCursorPosition(cursor);
}

void ModelCatalogPicker::updateRefresh()
{
    const auto target = loom_ai::modelCatalogEndpoint(endpoint_);
    refresh_->setEnabled(active_ && !thread_ && !target.isEmpty());
    refresh_->setToolTip(target.isEmpty() ? tr("列表刷新需要本机 /v1/chat/completions 端点，模型 ID 可手动填写。")
                                          : tr("读取 %1").arg(target.toString()));
}

void ModelCatalogPicker::invalidate()
{
    ++generation_;
    if (thread_) thread_->requestInterruption();
    if (choices_->count()) setChoices({});
    status_->hide();
    updateRefresh();
}

void ModelCatalogPicker::refresh()
{
    if (!refresh_->isEnabled()) return;
    auto result = std::make_shared<loom_ai::ModelCatalogResult>();
    thread_ = QThread::create([endpoint = endpoint_, key = credential_(), result]() mutable {
        *result = loom_ai::discoverLocalModels(endpoint, key, [] { return QThread::currentThread()->isInterruptionRequested(); });
        if (key) key->fill('\0');
    });
    thread_->setParent(this);
    status_->setText(tr("正在读取模型列表…"));
    status_->show();
    updateRefresh();
    connect(thread_, &QThread::finished, this, [this, result, generation = generation_] {
        thread_->wait();
        delete thread_;
        thread_ = nullptr;
        updateRefresh();
        if (generation != generation_) return;
        if (result->status == loom_ai::ModelStatus::Completed) {
            setChoices(result->models);
            status_->setText(result->models.isEmpty() ? tr("服务未列出模型，可手动填写 ID。")
                                                      : tr("服务列出 %1 个模型。").arg(result->models.size()));
        } else if (result->status == loom_ai::ModelStatus::Failed) {
            status_->setText(tr("读取失败。%1").arg(result->error));
        }
    }, Qt::QueuedConnection);
    thread_->start();
}
} // namespace loom::ai::ui
