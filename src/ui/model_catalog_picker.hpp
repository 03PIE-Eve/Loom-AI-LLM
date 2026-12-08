#pragma once

#include <QUrl>
#include <QWidget>
#include <functional>
#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QThread;

namespace loom::ai::ui {

class ModelCatalogPicker final : public QWidget {
public:
    using Credential = std::function<std::optional<QByteArray>()>;
    ModelCatalogPicker(const QString& model, Credential credential, QWidget* parent);
    ~ModelCatalogPicker() override;
    QLineEdit* editor() const;
    void setSource(bool enabled, const QUrl& endpoint);
    void invalidate();

private:
    void refresh();
    void setChoices(const QStringList& values);
    void updateRefresh();

    Credential credential_;
    QComboBox* choices_;
    QPushButton* refresh_;
    QLabel* status_;
    QThread* thread_ = nullptr;
    QUrl endpoint_;
    quint64 generation_ = 0;
    bool active_ = false;
};

} // namespace loom::ai::ui
