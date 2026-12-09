#pragma once
#include <QTextBrowser>

namespace loom::ai::ui {
class LocalMarkdownBrowser : public QTextBrowser {
public:
    explicit LocalMarkdownBrowser(QWidget* parent = nullptr);
    void showMarkdown(const QString& source);
};
}
