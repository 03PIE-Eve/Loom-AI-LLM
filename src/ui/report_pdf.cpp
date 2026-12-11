#include "report_pdf.hpp"
#include "local_markdown_browser.hpp"

#include <QAbstractTextDocumentLayout>
#include <QFileInfo>
#include <QPainter>
#include <QPdfWriter>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocumentFragment>
#include <QTextTable>

namespace loom::ai::ui {
namespace {
void prepareDocument(LocalMarkdownDocument& document, const QString& markdown)
{
    QFont font;
    font.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI"),
                      QStringLiteral("Microsoft YaHei"), QStringLiteral("Noto Sans CJK SC")});
    font.setPointSize(10);
    document.setDefaultFont(font);
    document.setDocumentMargin(0);
    auto option = document.defaultTextOption();
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    document.setDefaultTextOption(option);
    document.setMarkdown(markdown, localMarkdownFeatures);

    struct Fragment {
        int position, length;
        QTextCharFormat format;
    };
    QVector<Fragment> targets;
    for (auto block = document.begin(); block.isValid(); block = block.next()) {
        auto format = block.blockFormat();
        if (format.nonBreakableLines()) {
            format.setNonBreakableLines(false);
            QTextCursor(block).setBlockFormat(format);
        }
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            const auto format = fragment.charFormat();
            if (format.isImageFormat() || format.isAnchor() || format.hasProperty(QTextFormat::AnchorHref))
                targets.append({fragment.position(), fragment.length(), format});
        }
    }

    // Apply edits from the end so removing an image cannot invalidate earlier positions.
    QTextCursor cursor(&document);
    for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
        cursor.setPosition(it->position);
        cursor.setPosition(it->position + it->length, QTextCursor::KeepAnchor);
        auto format = it->format;
        if (format.isImageFormat()) {
            const auto label = format.stringProperty(QTextFormat::ImageAltText);
            if (label.isEmpty()) cursor.removeSelectedText();
            else cursor.insertText(label, QTextCharFormat{});
        } else {
            format.clearProperty(QTextFormat::IsAnchor);
            format.clearProperty(QTextFormat::AnchorHref);
            format.clearProperty(QTextFormat::AnchorName);
            cursor.setCharFormat(format);
        }
    }

}

void splitWideTable(LocalMarkdownDocument& document, const QTextTable& table, int columnsPerTable)
{
    const auto rows = table.rows();
    const auto columns = table.columns();
    QVector<QTextDocumentFragment> contents;
    contents.reserve(rows * columns);
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            const auto cell = table.cellAt(row, column);
            auto selection = cell.firstCursorPosition();
            selection.setPosition(cell.lastCursorPosition().position(), QTextCursor::KeepAnchor);
            contents.append(QTextDocumentFragment(selection));
        }
    }

    QTextCursor cursor(&document);
    cursor.setPosition(table.firstPosition() - 1);
    cursor.setPosition(table.lastPosition() + 1, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    for (int first = 0; first < columns;) {
        // Keep the leading column as the row's point of reference in subsequent tables.
        const int repeated = first ? 1 : 0;
        const auto count = qMin(columns - first, columnsPerTable - repeated);
        const auto* part = cursor.insertTable(rows, count + repeated);
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < count + repeated; ++column) {
                const int source = repeated && !column ? 0 : first + column - repeated;
                part->cellAt(row, column).firstCursorPosition().insertFragment(contents.at(row * columns + source));
            }
        }
        cursor.setPosition(part->lastPosition() + 1);
        first += count;
        if (first < columns) cursor.insertBlock();
    }
}

void formatTables(LocalMarkdownDocument& document, qreal pageWidth)
{
    const auto columnsPerTable = qMax(2, int(pageWidth / 52));
    for (auto* frame : document.rootFrame()->childFrames()) {
        const auto* table = qobject_cast<QTextTable*>(frame);
        if (table && table->columns() > columnsPerTable) splitWideTable(document, *table, columnsPerTable);
    }
    for (auto* frame : document.rootFrame()->childFrames()) {
        auto* table = qobject_cast<QTextTable*>(frame);
        if (!table || !table->columns()) continue;
        auto format = table->format();
        format.setWidth(QTextLength(QTextLength::PercentageLength, 100));
        format.setColumnWidthConstraints(QVector<QTextLength>(table->columns(),
            QTextLength(QTextLength::PercentageLength, 100.0 / table->columns())));
        format.setCellPadding(3);
        format.setCellSpacing(0);
        format.setBorder(1);
        format.setBorderBrush(QColor(204, 210, 217));
        format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
        format.setHeaderRowCount(1);
        table->setFormat(format);
    }
}

bool writePdf(QIODevice& output, const QString& markdown)
{
    QPdfWriter writer(&output);
    writer.setCreator(QStringLiteral("Loom AI"));
    writer.setResolution(96);
    if (!writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4), QPageLayout::Portrait,
                                         QMarginsF(16, 16, 16, 16), QPageLayout::Millimeter))) return false;

    LocalMarkdownDocument document;
    prepareDocument(document, markdown);
    document.documentLayout()->setPaintDevice(&writer);
    const QSizeF pageSize(writer.width(), writer.height());
    if (pageSize.isEmpty()) return false;
    formatTables(document, pageSize.width());
    document.setPageSize(pageSize);
    const auto pages = document.pageCount();
    if (pages < 1) return false;

    QPainter painter;
    if (!painter.begin(&writer)) return false;
    const QRectF pageRect(QPointF{}, pageSize);
    for (int page = 0; page < pages; ++page) {
        if (page && !writer.newPage()) return false;
        const auto offset = page * pageSize.height();
        painter.save();
        painter.setClipRect(pageRect);
        painter.translate(0, -offset);
        document.drawContents(&painter, pageRect.translated(0, offset));
        painter.restore();
    }
    return painter.end();
}
}

bool saveReportPdf(const QString& path, const QString& markdown)
{
    if (!QFileInfo(path).isAbsolute()) return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || !writePdf(file, markdown) ||
        file.error() != QFileDevice::NoError || file.size() <= 0) return false;
    return file.commit();
}
}
