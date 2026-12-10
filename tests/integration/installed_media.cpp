#include "installed_files.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QColor>
#include <QDir>
#include <QImage>
#include <QLabel>
#include <QTreeWidget>
#include <QPainter>
#include <QPdfWriter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextDocument>
#include <QUrl>
#include <cmath>
#include <iostream>

namespace {
const QString workspace = QStringLiteral("Media notebook");
const QString module = QStringLiteral("org.loom.ai.tool.files");
const QString markdown = QStringLiteral("# MEDIA_PRIVATE_MARKDOWN\n\n**Bold proof**\n\n"
                                        "![Local image](swatches.png)\n");
const QColor red(224, 33, 42), green(30, 178, 72), blue(26, 78, 223), yellow(246, 202, 25);

void writePdf(const QString& path, const QColor& first, const QColor& second)
{
    QSaveFile output(path);
    verify(output.open(QIODevice::WriteOnly), "could not write synthetic PDF fixture");
    {
        QPdfWriter pdf(&output);
        pdf.setResolution(72);
        verify(pdf.setPageSize(QPageSize(QSizeF(180, 120), QPageSize::Point)) &&
               pdf.setPageMargins(QMarginsF(), QPageLayout::Point), "could not set synthetic PDF page geometry");
        QPainter painter(&pdf);
        verify(painter.isActive(), "could not paint synthetic PDF fixture");
        painter.fillRect(painter.viewport(), first);
        verify(pdf.newPage(), "could not create the second synthetic PDF page");
        painter.fillRect(painter.viewport(), second);
    }
    verify(output.commit(), "could not publish synthetic PDF fixture");
}

void writeMedia(const QDir& root)
{
    verify(root.exists(), "missing isolated media directory");
    QImage swatches(120, 80, QImage::Format_RGB32);
    swatches.fill(red);
    {
        QPainter painter(&swatches);
        painter.fillRect(60, 0, 60, 80, blue);
    }
    verify(swatches.save(root.filePath("swatches.png"), "PNG"), "could not write synthetic PNG fixture");
    writePdf(root.filePath("document.pdf"), red, blue);
    QSaveFile notes(root.filePath("notes.md"));
    const auto source = markdown.toUtf8();
    verify(notes.open(QIODevice::WriteOnly) && notes.write(source) == source.size() && notes.commit(),
           "could not write synthetic Markdown fixture");
}

QImage visibleImage(InstalledHost& host)
{
    const auto* label = control<QLabel>(host, "loomAiMediaImage");
    return label->isVisible() ? label->pixmap(Qt::ReturnByValue).toImage() : QImage{};
}

bool closeColor(const QColor& actual, const QColor& expected)
{
    return std::abs(actual.red() - expected.red()) < 12 && std::abs(actual.green() - expected.green()) < 12 &&
           std::abs(actual.blue() - expected.blue()) < 12 && actual.alpha() == 255;
}

void expectPdfPage(InstalledHost& host, int number, const QColor& expected)
{
    until([&] {
        const auto image = visibleImage(host);
        return !image.isNull() && closeColor(image.pixelColor(image.width() / 2, image.height() / 2), expected) &&
               control<QLabel>(host, "loomAiMediaPage")->text() == QStringLiteral("第 %1 / 2 页").arg(number);
    }, "visible PDF page or raster pixels did not match the fixture");
    verify(control<QPushButton>(host, "loomAiMediaPrevious")->isEnabled() == (number == 2) &&
           control<QPushButton>(host, "loomAiMediaNext")->isEnabled() == (number == 1) &&
           !control<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled(), "wrong PDF paging or attachment controls");
}

void verifyImage(InstalledHost& host)
{
    selectInstalledFile(host, "swatches.png");
    until([&] {
        const auto image = visibleImage(host);
        return !image.isNull() && closeColor(image.pixelColor(image.width() / 4, image.height() / 2), red) &&
               closeColor(image.pixelColor(3 * image.width() / 4, image.height() / 2), blue);
    }, "visible PNG did not show both synthetic colors");
    verify(!control<QPushButton>(host, "loomAiMediaPrevious")->isVisible() &&
           !control<QPushButton>(host, "loomAiAttachWorkspaceFile")->isEnabled(), "static PNG advertised paging or model attachments");
    auto* fit = control<QCheckBox>(host, "loomAiMediaFit");
    verify(fit->isChecked() && fit->isEnabled(), "PNG sizing controls were unavailable");
    fit->click();
    verify(visibleImage(host).size() == QSize(120, 80), "native-size PNG omitted source pixels");
    fit->click();
}

void verifyMarkdown(InstalledHost& host, const QDir& evidence)
{
    selectInstalledFile(host, "notes.md");
    auto* raw = control<QPlainTextEdit>(host, "loomAiFilePreview");
    auto* formatted = control<QCheckBox>(host, "loomAiMarkdownFormatted");
    until([&] { return raw->isVisible() && raw->toPlainText() == markdown && formatted->isVisible(); },
          "Markdown source did not render the verified raw text");
    formatted->click();
    auto* preview = control<QTextBrowser>(host, "loomAiMarkdownPreview");
    until([&] { return preview->isVisible() && !raw->isVisible() && preview->toPlainText().contains("Bold proof"); },
          "Markdown format view did not replace the raw text");
    auto* doc = preview->document();
    verify(!preview->openLinks() && !preview->openExternalLinks() && doc->firstBlock().blockFormat().headingLevel() == 1 &&
           qvariant_cast<QImage>(doc->resource(QTextDocument::ImageResource, QUrl("swatches.png"))).size() == QSize(1, 1),
           "Markdown presentation did not format the heading or isolate linked content");
    host.capture(evidence.filePath("media-local-markdown.png"));
    formatted->click();
    verify(raw->isVisible() && raw->toPlainText() == markdown && !preview->isVisible(), "switching Markdown view changed the source");
}
}

void exerciseInstalledMedia(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    const QDir root(trial);
    const QDir output(evidence);
    const QDir directory(root.filePath("records"));
    if (phase == "live-media-preview") {
        verify(root.mkdir("records"), "cannot allocate the synthetic media directory");
        writeMedia(directory);
        stageInstalledMediaUpgrade(host, directory.path(), workspace, evidence);
        return;
    }

    const auto installed = host.installed(module);
    verify(!installed.pending, "restart did not activate the upgraded Files package");
    std::cout << module.toStdString() << " " << installed.version.toStdString() << " "
              << installed.packageHash.toStdString() << std::endl;
    selectInstalledWorkspace(host, workspace);
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    until([&] { return sessions->topLevelItemCount() == 1; }, "cold media workspace lost its conversation");
    sessions->setCurrentItem(sessions->topLevelItem(0));
    openInstalledFilePanel(host);
    verify(visibleImage(host).isNull(), "preview pixels persisted when the workspace reopened");
    const auto pdf = QStringLiteral("document.pdf");
    if (phase == "reopen-media-preview") {
        selectInstalledFile(host, pdf);
        expectPdfPage(host, 1, green);
        host.capture(output.filePath("media-reopened.png"));
        verify(answersWith(host, "81") == 1 && answersWith(host, "26") == 1, "reopened workspace lost a saved direct answer");
        return;
    }

    verifyImage(host);
    host.capture(output.filePath("media-local-image.png"));
    selectInstalledFile(host, pdf);
    expectPdfPage(host, 1, red);
    auto* next = control<QPushButton>(host, "loomAiMediaNext");
    next->click();
    expectPdfPage(host, 2, blue);
    host.capture(output.filePath("media-pdf-page2.png"));
    control<QPushButton>(host, "loomAiMediaPrevious")->click();
    expectPdfPage(host, 1, red);

    writePdf(directory.filePath(pdf), green, yellow);
    next->click();
    until([&] { return control<QLabel>(host, "loomAiFileStatus")->text().contains(QStringLiteral("请重新读取首页")); },
          "replacing the file did not reject the stale PDF page request");
    verify(visibleImage(host).isNull() && !next->isEnabled(), "stale PDF retained a raster or allowed paging");
    host.capture(output.filePath("media-stale-pdf.png"));
    control<QPushButton>(host, "loomAiMediaRefresh")->click();
    expectPdfPage(host, 1, green);
    next->click();
    expectPdfPage(host, 2, yellow);
    verifyMarkdown(host, output);
    verify(!control<QCheckBox>(host, "loomAiAllowMaterialUpload")->isVisible() &&
           control<QPlainTextEdit>(host, "loomAiPrompt")->toPlainText().isEmpty(), "preview data changed the draft or granted an upload");
    submit(host, "What is thirteen plus thirteen? Answer with digits only.");
    until([&] { return answersWith(host, "26") == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
          "direct follow-up did not complete after the media previews", 65000);
}
