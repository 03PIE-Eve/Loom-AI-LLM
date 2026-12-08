#pragma once
#include <loom_ai/workspace_review.hpp>
#include <QWidget>
#include <memory>

class QLabel;
class QListWidget;
class QPlainTextEdit;

namespace loom::ai::ui {
using ReviewReport = loom_ai::ports::WorkspaceReviewReport;
struct WorkspaceReviewScope {
    QString workspace;
    loom_ai::ports::WorkspaceRoot root;
    bool operator==(const WorkspaceReviewScope& other) const {
        return workspace == other.workspace && root.path == other.root.path && root.identity == other.root.identity;
    }
};

QString workspaceReviewSummary(const QString& metadata);

class WorkspaceReviewPane final : public QWidget {
public:
    explicit WorkspaceReviewPane(QWidget* parent);
    void present(const QString& metadata, std::shared_ptr<const ReviewReport> report);
protected:
    void hideEvent(QHideEvent*) override;
private:
    void select();
    QLabel* status_;
    QListWidget* files_;
    QPlainTextEdit* diff_;
    std::shared_ptr<const ReviewReport> report_;
};
}
