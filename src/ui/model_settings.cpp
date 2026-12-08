#include "workbench_view.hpp"
#include "model_catalog_picker.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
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
    fields->addRow(tr("提供方"), provider);
    fields->addRow(tr("模型 ID"), catalog);
    fields->addRow(tr("WSL vLLM 回环端点"), endpoint);
    fields->addRow(tr("API 密钥"), key);
    fields->addRow(clear);
    layout->addLayout(fields);

    auto updateFields = [provider, catalog, endpoint, key, clear, saved = modelSettings_] {
        const bool remote = provider->currentData() == QStringLiteral("vllm");
        const bool stored = remote && saved.hasApiKey && endpoint->text().trimmed() == saved.endpoint;
        catalog->setSource(remote, QUrl(endpoint->text().trimmed(), QUrl::StrictMode));
        endpoint->setEnabled(remote);
        key->setEnabled(remote && !clear->isChecked());
        key->setPlaceholderText(stored ? tr("已配置，留空保留") : tr("可选，服务启用鉴权时填写"));
        clear->setEnabled(stored);
    };
    updateFields();
    connect(key, &QLineEdit::textChanged, catalog, &ModelCatalogPicker::invalidate);
    connect(clear, &QCheckBox::toggled, catalog, &ModelCatalogPicker::invalidate);
    connect(dialog, &QDialog::finished, catalog, &ModelCatalogPicker::invalidate);
    connect(provider, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog,
        [updateFields](int) { updateFields(); });
    connect(clear, &QCheckBox::toggled, dialog, [key, updateFields](bool remove) {
        if (remove) key->clear();
        updateFields();
    });
    connect(endpoint, &QLineEdit::textChanged, dialog, [key, clear, updateFields] {
        clear->setChecked(false);
        key->clear();
        updateFields();
    });
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
    actions->setObjectName(QStringLiteral("loomAiModelActions"));
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, key, [key](int) { key->clear(); });
    connect(actions, &QDialogButtonBox::accepted, this, [this, dialog, provider, modelId, endpoint, key, clear] {
        const auto id = provider->currentData().toString();
        const bool remote = id == QStringLiteral("vllm");
        auto credential = remote && !clear->isChecked() ? key->text() : QString{};
        key->clear();
        emit modelSettingsRequested(id, remote ? modelId->text().trimmed() : QString{},
            remote ? endpoint->text().trimmed() : QString{}, credential, remote && clear->isChecked());
        credential.fill(QChar{});
        dialog->accept();
    });
    dialog->open();
}

} // namespace loom::ai::ui
