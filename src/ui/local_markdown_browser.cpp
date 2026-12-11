#include "local_markdown_browser.hpp"
#include <QImage>

namespace loom::ai::ui {
QVariant LocalMarkdownDocument::loadResource(int type, const QUrl&)
{
    // A valid empty image prevents the text image handler from opening a fallback file or URL.
    if (type == QTextDocument::ImageResource) {
        QImage placeholder(1, 1, QImage::Format_ARGB32_Premultiplied);
        placeholder.fill(Qt::transparent);
        return placeholder;
    }
    return {};
}

LocalMarkdownBrowser::LocalMarkdownBrowser(QWidget* parent) : QTextBrowser(parent)
{
    setDocument(new LocalMarkdownDocument(this));
    setOpenLinks(false);
    setOpenExternalLinks(false);
}
void LocalMarkdownBrowser::showMarkdown(const QString& source)
{
    document()->setMarkdown(source, localMarkdownFeatures);
}
}
