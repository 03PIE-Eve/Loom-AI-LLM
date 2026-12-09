#pragma once
#include <loom_ai/workspace_query.hpp>
#include <QWidget>
#include <variant>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace loom::ai::ui {
class WorkspaceSearchPane final : public QWidget {
    Q_OBJECT
public:
    explicit WorkspaceSearchPane(QWidget* parent);
    void setServicesForScope(bool literal, bool query);
    void selectDirectory(const QString& directory);
    void reset();
    void deliver(const QString& id, const loom_ai::ports::WorkspaceMatches&, const QString& error);
    void deliverQuery(const QString& id, const loom_ai::ports::WorkspaceQueryResult&, const QString& error);
Q_SIGNALS:
    void requested(const QString& id, const QString& relativeDirectory, const QString& query);
    void queryRequested(const QString& id, const QString& relativeDirectory, const loom_ai::ports::WorkspaceQuerySpec&);
    void invalidated();
    void matchOpened(const loom_ai::ports::WorkspaceMatch& match, const QString& query);
    void regexMatchOpened(const loom_ai::ports::WorkspaceRegexMatch& match);
    void pathOpened(const QString& relativeFile);
private:
    using Hit = std::variant<loom_ai::ports::WorkspaceMatch, loom_ai::ports::WorkspacePathMatch, loom_ai::ports::WorkspaceRegexMatch>;
    QString mode() const;
    bool inRange(const QString& path) const;
    bool beginDelivery(const QString& id, const QString& error);
    void present(QVector<Hit>, int skipped, bool truncated);
    void updateMode();
    void invalidate();
    void start();
    void openMatch();
    QLineEdit* input_;
    QLineEdit* include_;
    QComboBox* mode_;
    QComboBox* scope_;
    QPushButton* find_;
    QListWidget* hits_;
    QPushButton* open_;
    QLabel* status_;
    bool literalAvailable_ = false, queryAvailable_ = false;
    QString directory_, searchedDirectory_, request_, query_, requestedMode_;
    QVector<Hit> matches_;
};
}
