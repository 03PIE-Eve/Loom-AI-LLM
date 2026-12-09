#pragma once
#include <loom_ai/workspace_media.hpp>
#include <QPixmap>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPushButton;
class QScrollArea;

namespace loom::ai::ui {
QString workspaceMediaType(const QString& path);

class WorkspaceMediaPane final : public QWidget {
    Q_OBJECT
public:
    explicit WorkspaceMediaPane(QWidget* parent);
    void reset();
    void open(const QString& relative, const QString& type, bool available);
    void deliver(const QString& request, const loom_ai::ports::WorkspaceMediaPreview&, const QString& error);
Q_SIGNALS:
    void requested(const QString& request, const QString& relative, int page, const QByteArray& expected);
    void invalidated();
    void feedback(const QString& message);
protected:
    bool eventFilter(QObject* object, QEvent* event) override;
private:
    void requestPage(int page, bool refresh);
    void controls();
    void scale();
    QString path_, type_, request_;
    QByteArray digest_;
    int requestedPage_ = 0, page_ = -1, pages_ = 0;
    bool available_ = false;
    QPixmap pixmap_;
    QScrollArea* scroll_;
    QLabel* image_;
    QLabel* number_;
    QCheckBox* fit_;
    QPushButton *previous_, *next_, *refresh_;
};
}
