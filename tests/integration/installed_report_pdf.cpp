#include "installed_report_pdf.hpp"
#include "installed_chat.hpp"

#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace {
const auto mainMarker = QStringLiteral("项目实测报告");
const auto alternateMarker = QStringLiteral("PDF-ALTERNATE-ANSWER");
const auto otherMarker = QStringLiteral("PDF-SECOND-CONVERSATION");

void chooseConversation(const InstalledHost& host, const QString& id)
{
    auto* tree = control<QTreeWidget>(host, "loomAiSessions");
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if ((*it)->data(0, Qt::UserRole).toString() == id) {
            tree->setCurrentItem(*it);
            return;
        }
    }
    verify(false, "installed report fixture could not select its persisted conversation");
}

QDialog* previewReport(const InstalledHost& host, const QString& marker)
{
    QPushButton* report = nullptr;
    until([&] {
        report = reportForAnswer(host, marker);
        return report && report->isVisible() && report->isEnabled();
    }, "a saved answer has no report action");
    report->click();
    auto* preview = control<QDialog>(host, "loomAiReportPreview");
    verify(preview->isVisible(), "report preview did not open");
    return preview;
}

QPointer<QFileDialog> openPicker(QDialog* preview, bool pdf = true)
{
    auto* exportAction = preview->findChild<QPushButton*>(pdf ? "loomAiExportPdf" : "loomAiExport");
    verify(exportAction && exportAction->isEnabled(), pdf ? "PDF export is unavailable" : "Markdown export is unavailable");
    exportAction->click();
    const auto* expectedId = pdf ? "loomAiExportPdfPath" : "loomAiExportPath";
    for (auto* picker : preview->findChildren<QFileDialog*>(expectedId)) {
        if (!picker->isVisible()) continue;
        verify(picker->acceptMode() == QFileDialog::AcceptSave, "export picker is not in Save mode");
        if (pdf) {
            verify(picker->defaultSuffix() == "pdf" && picker->nameFilters().join('|').contains("*.pdf"),
                   "PDF save picker is missing its default extension or filter");
        }
        return picker;
    }
    verify(false, "report path picker did not open");
    return {};
}

void choosePath(const QPointer<QFileDialog>& picker, const QString& path)
{
    verify(picker && QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
           "could not select the isolated report destination");
    if (picker && picker->isVisible()) picker->reject();
}

void verifyInvalidated(const QPointer<QFileDialog>& picker, const QString& path)
{
    verify(!picker || !picker->isVisible(), "an abandoned report path picker was still visible");
    if (picker) {
        verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
               "could not exercise a late fileSelected signal");
    }
    verify(!QFileInfo::exists(path), "an abandoned report path picker committed an export");
}

void exportPdf(QDialog* preview, const QDir& evidence, const char* name)
{
    const auto path = evidence.filePath(QString::fromLatin1(name));
    choosePath(openPicker(preview), path);
    verify(QFileInfo(path).size() > 0, "selected report path did not receive a PDF");
    preview->reject();
}

void exerciseMainReport(const InstalledHost& host, const QDir& trial, const QDir& evidence)
{
    chooseConversation(host, QStringLiteral("pdf-main"));
    auto* preview = previewReport(host, mainMarker);
    auto* status = preview->findChild<QLabel*>("loomAiExportStatus");
    verify(status, "report preview has no export status");

    const auto cancelled = openPicker(preview);
    cancelled->reject();
    verifyInvalidated(cancelled, trial.filePath("cancelled.pdf"));

    // A directory at the target forces a failed save without risking any preexisting file.
    const auto blocked = trial.filePath("destination-is-directory.pdf");
    verify(QDir().mkpath(blocked), "could not prepare failure destination");
    choosePath(openPicker(preview), blocked);
    verify(QFileInfo(blocked).isDir() && !status->text().trimmed().isEmpty(),
           "failed PDF save did not preserve the destination and surface its result");
    const auto failure = status->text();
    const auto pdf = evidence.filePath(QStringLiteral("report-unicode-multipage.pdf"));
    choosePath(openPicker(preview), pdf);
    verify(QFileInfo(pdf).size() > 0 && status->text() != failure, "PDF export did not recover after a save failure");

    const auto activePdf = openPicker(preview);
    auto* markdownAction = preview->findChild<QPushButton*>("loomAiExport");
    verify(markdownAction, "PDF preview lost its existing Markdown control");
    markdownAction->click();
    verify(activePdf && activePdf->isVisible() && !preview->findChild<QFileDialog*>("loomAiExportPath"),
           "a second format opened a competing path picker");
    activePdf->reject();
    const auto markdown = openPicker(preview, false);
    verifyInvalidated(activePdf, trial.filePath("replaced-format.pdf"));
    const auto md = evidence.filePath(QStringLiteral("report-unicode-multipage.md"));
    choosePath(markdown, md);
    verify(QFileInfo(md).size() > 0, "PDF changes broke Markdown export from the same preview");

    const auto replacedReport = openPicker(preview);
    const QPointer<QDialog> original = preview;
    preview = previewReport(host, alternateMarker);
    verify(!original || !original->isVisible(), "replacing a report left its old preview visible");
    verifyInvalidated(replacedReport, trial.filePath("replaced-report.pdf"));

    const auto changedConversation = openPicker(preview);
    const QPointer<QDialog> alternate = preview;
    chooseConversation(host, QStringLiteral("pdf-other"));
    until([&] { return answersWith(host, otherMarker) > 0; }, "did not switch to the other report owner");
    verify(!alternate || !alternate->isVisible(), "changing conversation left an old report preview visible");
    verifyInvalidated(changedConversation, trial.filePath("changed-owner.pdf"));
    exportPdf(previewReport(host, otherMarker), evidence, "report-second-conversation.pdf");
}
}

void exerciseInstalledReportPdf(InstalledHost& host, const QDir& trial, const QDir& evidence, bool reopen)
{
    if (!reopen) {
        exerciseMainReport(host, trial, evidence);
        return;
    }

    chooseConversation(host, QStringLiteral("pdf-main"));
    auto* reviews = control<QPushButton>(host, "loomAiDelegatedReviews");
    until([&] { return reviews->isVisible() && reviews->isEnabled(); }, "cold history has no delegated report catalog");
    reviews->click();
    auto* menu = control<QMenu>(host, "loomAiDelegatedReviewCatalog");
    verify(menu->isVisible() && menu->actions().size() == 1, "cold history did not recover the delegated report");
    menu->actions().front()->trigger();
    auto* child = control<QWidget>(host, "loomAiDelegatedReview");
    auto* childExport = child->findChild<QPushButton*>("loomAiExportDelegatedReview");
    verify(child->isVisible() && childExport && childExport->isEnabled(), "cold delegated report has no export action");
    childExport->click();
    auto* childReport = child->findChild<QDialog*>("loomAiReportPreview");
    verify(childReport && childReport->isVisible(), "delegated report did not use the shared report preview");
    exportPdf(childReport, evidence, "report-delegated.pdf");
    childExport->click();
    childReport = child->findChild<QDialog*>("loomAiReportPreview");
    verify(childReport && childReport->isVisible(), "could not reopen the delegated report preview");
    const auto abandonedChild = openPicker(childReport);
    auto* back = child->findChild<QPushButton*>("loomAiReturnFromDelegatedReview");
    verify(back && back->isVisible(), "delegated report has no parent navigation");
    back->click();
    verifyInvalidated(abandonedChild, trial.filePath("closed-delegated-owner.pdf"));

    auto* catalog = control<QPushButton>(host, "loomAiDeliverables");
    until([&] { return catalog->isVisible() && catalog->isEnabled(); }, "cold history has no deliverable catalog");
    catalog->click();
    auto* dialog = control<QDialog>(host, "loomAiDeliverablesDialog");
    auto* list = dialog->findChild<QListWidget*>("loomAiDeliverableList");
    auto* action = dialog->findChild<QPushButton*>("loomAiPreviewDeliverable");
    verify(dialog->isVisible() && list && list->count() == 1 && list->currentItem() &&
           list->currentItem()->data(Qt::UserRole).toString() == "pdf-plan-run" && action && action->isEnabled(),
           "cold deliverable catalog did not show the expected saved plan");
    action->click();
    auto* plan = dialog->findChild<QDialog*>("loomAiReportPreview");
    verify(plan && plan->isVisible(), "deliverables did not use the shared report preview");
    exportPdf(plan, evidence, "report-deliverable.pdf");
    dialog->reject();

    exportPdf(previewReport(host, mainMarker), evidence, "report-reopened.pdf");
}
