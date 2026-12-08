#pragma once

#include <QListWidget>
#include <functional>

class QPlainTextEdit;

namespace loom::ai::ui {

/** A keyboard-navigable completion list. The editor keeps focus and owns the trigger text. */
class ComposerMenu final : public QListWidget {
public:
    struct Choice {
        QString id;
        QString label;
    };
    using Choices = std::function<QVector<Choice>(QChar)>;
    using Activate = std::function<void(const QString&)>;

    ComposerMenu(QPlainTextEdit* editor, Choices choices, Activate activate);
    void refreshIfOpen();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refresh();
    void accept(QListWidgetItem* item);

    QPlainTextEdit* editor_;
    Choices choices_;
    Activate activate_;
    int tokenStart_ = 0;
};

} // namespace loom::ai::ui
