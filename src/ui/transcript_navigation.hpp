#pragma once

#include <QPointer>
#include <QVector>
#include <QWidget>
#include <functional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;

namespace loom::ai::ui {

struct TranscriptEntry {
    QString id;
    QString text;
    QPointer<QWidget> body;
    bool question = false;
};

class TranscriptNavigation final : public QWidget {
public:
    TranscriptNavigation(QScrollArea* scroll, std::function<void()> jumped, QWidget* parent);
    void replaceEntries(QVector<TranscriptEntry> entries);
    void resetConversation();
    void focusQuery();
    void reveal(const QString& id);
    bool scrollToEntry(const QString& id, bool keepVisiblePosition = false);
    void clearHighlight();
    bool holdingPosition() const;

private:
    struct Match { int entry; int offset; };
    void search(bool edited);
    void showMatch(int index, bool navigate);
    void step(int direction);
    void jump(QWidget* body, int top);
    void updateCounter();

    QScrollArea* scroll_;
    std::function<void()> jumped_;
    QLineEdit* query_;
    QComboBox* outline_;
    QLabel* counter_;
    QPushButton* previous_;
    QPushButton* next_;
    QVector<TranscriptEntry> entries_;
    QVector<Match> matches_;
    int selected_ = -1;
    QString anchored_;
    QPointer<QWidget> marked_;
};

} // namespace loom::ai::ui
