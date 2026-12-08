#pragma once

#include "../context_scope.hpp"
#include "workbench_view.hpp"
#include <QDialog>

class QTabWidget;
class QPlainTextEdit;

namespace loom::ai::ui {

class ContextSummaryDialog final : public QDialog {
    Q_OBJECT
public:
    ContextSummaryDialog(const QString& id, QVector<loom_ai::ContextSummaryTurn> turns, const QUrl& endpoint,
                         const QString& model, const QString& activeText, bool canGenerate, QWidget* parent);
    const QString id;
    bool matches(const QVector<Message>& transcript) const;
    void receive(const QString& preview, const QString& error);

Q_SIGNALS:
    void generate(const QString& endRunId);
    void apply();
    void restore();

private:
    void showSource(int index);
    QVector<loom_ai::ContextSummaryTurn> turns_;
    QTabWidget* tabs_;
    QComboBox* end_;
    QPlainTextEdit* source_;
    QPlainTextEdit* preview_;
    QLabel* status_;
    QPushButton* generate_;
    QPushButton* apply_;
    QPushButton* restore_ = nullptr;
    enum class Stage { Choose, Generating, Preview, Applying } stage_ = Stage::Choose;
};

} // namespace loom::ai::ui
