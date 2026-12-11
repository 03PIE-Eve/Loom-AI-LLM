#pragma once

#include <QByteArray>
#include <QDialog>
#include <QPointer>
#include <QVector>

class QComboBox;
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

    void setDiagnostic(const QJsonDocument& diagnostic, const QVector<QString>& codes);

private:
    QString selectedRunCode() const;
    void updateRunCode();
    void exportDiagnostic();

    QLabel* scope_ = nullptr;
    QLabel* status_ = nullptr;
    QComboBox* run_ = nullptr;
    QLabel* runCode_ = nullptr;
    QLabel* runHint_ = nullptr;
    QPushButton* copyCode_ = nullptr;
    QPlainTextEdit* preview_ = nullptr;
    QPushButton* save_ = nullptr;
    QPointer<QFileDialog> picker_;
    QByteArray json_;
    QVector<QString> codes_;
};

} // namespace loom::ai::ui
