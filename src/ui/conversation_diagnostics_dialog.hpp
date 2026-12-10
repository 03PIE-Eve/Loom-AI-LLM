#pragma once

#include <QByteArray>
#include <QDialog>
#include <QPointer>

class QFileDialog;
class QJsonDocument;
class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace loom::ai::ui {

class ConversationDiagnosticsDialog final : public QDialog {
    Q_OBJECT

public:
    explicit ConversationDiagnosticsDialog(QWidget* parent);

    void setDiagnostic(const QJsonDocument& diagnostic);

private:
    void exportDiagnostic();

    QLabel* scope_ = nullptr;
    QLabel* status_ = nullptr;
    QPlainTextEdit* preview_ = nullptr;
    QPushButton* save_ = nullptr;
    QPointer<QFileDialog> picker_;
    QByteArray json_;
};

} // namespace loom::ai::ui
