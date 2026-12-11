#pragma once
#include <QTextBrowser>
#include <QTextDocument>

namespace loom::ai::ui {
inline constexpr auto localMarkdownFeatures = QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                                               QTextDocument::MarkdownNoHTML;

class LocalMarkdownDocument final : public QTextDocument {
public:
    using QTextDocument::QTextDocument;
protected:
    QVariant loadResource(int type, const QUrl&) override;
};

class LocalMarkdownBrowser : public QTextBrowser {
public:
    explicit LocalMarkdownBrowser(QWidget* parent = nullptr);
    void showMarkdown(const QString& source);
};
}
