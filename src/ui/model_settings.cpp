#include "workbench_view.hpp"
#include "model_catalog_picker.hpp"
#include "../model/model_gateway.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

namespace loom::ai::ui {

void WorkbenchView::openModelSettings()
{
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(QStringLiteral("loomAiModelSettings"));
    dialog->setWindowTitle(tr("模型与凭据"));
    dialog->setMinimumWidth(410);
    auto* layout = new QVBoxLayout(dialog);
    auto* fields = new QFormLayout;
    auto* provider = new QComboBox(dialog);
    provider->setObjectName(QStringLiteral("loomAiProvider"));
    provider->addItem(tr("离线重放"), QStringLiteral("replay"));
    provider->addItem(tr("本机 vLLM"), QStringLiteral("vllm"));
    provider->setCurrentIndex(qMax(0, provider->findData(modelSettings_.provider)));
    const ModelSettings localDefault;
    auto* endpoint = new QLineEdit(modelSettings_.endpoint.isEmpty() || modelSettings_.provider == "replay"
        ? localDefault.endpoint : modelSettings_.endpoint, dialog);
    endpoint->setObjectName(QStringLiteral("loomAiEndpoint"));
    endpoint->setPlaceholderText(localDefault.endpoint);
    auto* key = new QLineEdit(dialog);
    key->setObjectName(QStringLiteral("loomAiApiKey"));
    key->setEchoMode(QLineEdit::Password);
    key->setPlaceholderText(modelSettings_.hasApiKey ? tr("已配置，留空保留") : tr("可选，服务启用鉴权时填写"));
    auto* clear = new QCheckBox(tr("删除已保存密钥"), dialog);
    clear->setObjectName(QStringLiteral("loomAiClearApiKey"));
    auto* catalog = new ModelCatalogPicker(modelSettings_.model.isEmpty() || modelSettings_.provider == "replay"
        ? localDefault.model : modelSettings_.model, [key, clear]() -> std::optional<QByteArray> {
            if (clear->isChecked()) return QByteArray{};
            return key->text().isEmpty() ? std::nullopt : std::optional<QByteArray>{key->text().toUtf8()};
        }, dialog);
    auto* modelId = catalog->editor();
    auto* images = new QCheckBox(tr("模型支持图片输入"), dialog);
    images->setObjectName(QStringLiteral("loomAiEnableImageInput"));
    images->setToolTip(tr("启用后可在直接问答中选择 PNG 或 JPEG，发送前仍需确认。"));
    images->setChecked(modelSettings_.provider == QStringLiteral("vllm") && modelSettings_.imageInputEnabled);
    auto* autoCompact = new QCheckBox(tr("自动压缩长对话上下文"), dialog);
    autoCompact->setObjectName(QStringLiteral("loomAiAutoCompactContext"));
    autoCompact->setChecked(modelSettings_.autoCompactContext && modelSettings_.provider == QStringLiteral("vllm") &&
        endpoint->text() == modelSettings_.endpoint && modelId->text() == modelSettings_.model);
    auto* compactionHelp = new QLabel(tr("适用于同一本机模型和地址的直接问答。本机 vLLM 会为获准的历史文字与本轮输入计算 Token 数，"
        "接近上限时摘要较早的问答。本轮附件与历史各自确认发送范围。附件计量需要模型服务支持。"), dialog);
    compactionHelp->setWordWrap(true);
    autoCompact->setAccessibleDescription(compactionHelp->text());
    auto* autoTitle = new QCheckBox(tr("自动生成首轮会话标题"), dialog);
    autoTitle->setObjectName(QStringLiteral("loomAiAutoTitle"));
    autoTitle->setChecked(modelSettings_.autoTitle && modelSettings_.provider == QStringLiteral("vllm") &&
        endpoint->text() == modelSettings_.endpoint && modelId->text() == modelSettings_.model);
    const auto titleHelp = tr("新会话的首轮直接问答成功后，额外将首条问题的开头发送给同一本机模型生成标题。");
    autoTitle->setToolTip(titleHelp);
    autoTitle->setAccessibleDescription(titleHelp);
    fields->addRow(tr("提供方"), provider);
    fields->addRow(tr("模型 ID"), catalog);
    fields->addRow(tr("WSL vLLM 回环端点"), endpoint);
    fields->addRow(images);
    fields->addRow(autoCompact);
    fields->addRow(compactionHelp);
    fields->addRow(autoTitle);
    fields->addRow(tr("API 密钥"), key);
    fields->addRow(clear);
    layout->addLayout(fields);

    auto updateFields = [provider, catalog, modelId, endpoint, key, clear, images, autoCompact, autoTitle, saved = modelSettings_] {
        const bool remote = provider->currentData() == QStringLiteral("vllm");
        const bool stored = remote && saved.hasApiKey && endpoint->text().trimmed() == saved.endpoint;
        const QUrl route(endpoint->text().trimmed(), QUrl::StrictMode);
        const bool localModel = remote && !modelId->text().trimmed().isEmpty() && loom_ai::isLocalModelEndpoint(route);
        catalog->setSource(remote, route);
        endpoint->setEnabled(remote);
        images->setEnabled(localModel);
        const bool standardLocalChat = localModel && route.path(QUrl::FullyEncoded) == QStringLiteral("/v1/chat/completions");
        autoCompact->setEnabled(standardLocalChat);
        autoTitle->setEnabled(standardLocalChat);
        if (!standardLocalChat) {
            autoCompact->setChecked(false);
            autoTitle->setChecked(false);
        }
        key->setEnabled(remote && !clear->isChecked());
        key->setPlaceholderText(stored ? tr("已配置，留空保留") : tr("可选，服务启用鉴权时填写"));
        clear->setEnabled(stored);
    };
    updateFields();
    connect(key, &QLineEdit::textChanged, catalog, &ModelCatalogPicker::invalidate);
    connect(clear, &QCheckBox::toggled, catalog, &ModelCatalogPicker::invalidate);
    connect(dialog, &QDialog::finished, catalog, &ModelCatalogPicker::invalidate);
    const auto resetCapabilities = [images, autoCompact, autoTitle, updateFields] {
        images->setChecked(false);
        autoCompact->setChecked(false);
        autoTitle->setChecked(false);
        updateFields();
    };
    connect(provider, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, resetCapabilities);
    connect(modelId, &QLineEdit::textChanged, dialog, resetCapabilities);
    connect(clear, &QCheckBox::toggled, dialog, [key, updateFields](bool remove) {
        if (remove) key->clear();
        updateFields();
    });
    connect(endpoint, &QLineEdit::textChanged, dialog, [key, clear, resetCapabilities] {
        clear->setChecked(false);
        key->clear();
        resetCapabilities();
    });
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
    actions->setObjectName(QStringLiteral("loomAiModelActions"));
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, key, [key](int) { key->clear(); });
    connect(actions, &QDialogButtonBox::accepted, this,
        [this, dialog, provider, modelId, endpoint, key, clear, images, autoCompact, autoTitle] {
            const auto id = provider->currentData().toString();
            const bool remote = id == QStringLiteral("vllm");
            const auto model = remote ? modelId->text().trimmed() : QString{};
            const auto url = remote ? endpoint->text().trimmed() : QString{};
            const bool clearCredential = remote && clear->isChecked();
            auto credential = remote && !clearCredential ? key->text() : QString{};
            const bool imageInputEnabled = images->isEnabled() && images->isChecked();
            const bool autoCompactContext = autoCompact->isEnabled() && autoCompact->isChecked();
            key->clear();
            emit modelSettingsRequested(id, model, url, credential, clearCredential, imageInputEnabled, autoCompactContext,
                                        autoTitle->isEnabled() && autoTitle->isChecked());
            credential.fill(QChar{});
            dialog->accept();
        });
    dialog->open();
}

} // namespace loom::ai::ui
