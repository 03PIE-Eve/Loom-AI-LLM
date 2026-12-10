#include "installed_files.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>

namespace {
void inspectReport(InstalledHost& host, const QJsonArray& changes, bool cold)
{
    auto* open = control<QPushButton>(host, "loomAiOpenWorkspaceReview");
    open->click();
    auto* files = control<QListWidget>(host, "loomAiWorkspaceReviewFiles");
    auto* diff = control<QPlainTextEdit>(host, "loomAiWorkspaceReviewDiff");
    auto* status = control<QLabel>(host, "loomAiWorkspaceReviewStatus");
    verify(files->isVisible(), "clicking the run's review card did not open the review pane");
    const auto summary = QString("review pane has %1 files, status %2").arg(files->count()).arg(status->text()).toUtf8();
    verify(files->count() == changes.size() && status->text().contains(QStringLiteral("本地采集时间")), summary.constData());
    verify(diff->isReadOnly(), "file comparison is not read-only");
    verify(status->text().contains(QStringLiteral("差异正文已释放")) == cold, "incorrect diff retention status");
    for (const auto& value : changes) {
        const auto change = value.toObject();
        const auto rows = files->findItems(change["path"].toString() + " ", Qt::MatchStartsWith);
        verify(rows.size() == 1, "expected relative path missing from changes");
        auto* row = rows.first();
        verify(row->data(Qt::UserRole).toString() == change["path"].toString() &&
               row->data(Qt::UserRole + 1).toString() == change["kind"].toString() &&
               row->text().contains(QString("+%1 / −%2").arg(change["added"].toInt()).arg(change["removed"].toInt())),
               "file path, kind or line counts mismatch");
        files->setCurrentItem(row);
        const auto text = diff->toPlainText();
        if (cold) {
            verify(text == QStringLiteral("此文件的差异正文已释放。"), "historical review unexpectedly recovered file contents");
        } else {
            for (const auto& line : change["lines"].toArray())
                verify(text.split('\n').contains(line.toString()), "wrong before/after line number, sign or content in diff");
        }
    }
}
}

void exerciseInstalledWorkspaceReview(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase)
{
    const QString workspace = QStringLiteral("Review notebook");
    const QDir root(trial);
    if (phase == "live-workspace-review") {
        stageInstalledReviewUpgrade(host, qEnvironmentVariable("LOOM_AI_TEST_REVIEW_PRIOR_FILES"),
                                    qEnvironmentVariable("LOOM_AI_TEST_FILES_PACKAGE"), root.filePath("records"), workspace, evidence);
        return;
    }
    verify(!host.installed("org.loom.ai.tool.files").pending, "restart did not load the Files review package");
    selectInstalledWorkspace(host, workspace);
    auto* record = control<QCheckBox>(host, "loomAiReviewThisTurn");
    until([&] { return record->isVisible() && record->isEnabled(); }, "named workspace with the associated root does not offer review");
    verify(!record->isChecked(), "review was enabled automatically");
    QFile fixture(root.filePath("review.json"));
    verify(fixture.open(QIODevice::ReadOnly), "missing review fixture");
    const auto config = QJsonDocument::fromJson(fixture.readAll()).object();
    const auto changes = config["changes"].toArray();
    verify(changes.size() == 3, "test needs added, edited and deleted files");
    const bool cold = phase == "reopen-workspace-review";
    if (cold) {
        auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
        until([&] { return sessions->topLevelItemCount() == 1; }, "review workspace lost its conversation");
        sessions->setCurrentItem(sessions->topLevelItem(0));
    } else {
        record->click();
        verify(record->isChecked(), "review checkbox did not accept user choice");
        submit(host, config["first"].toString());
    }
    until([&] {
        return answersWith(host, "169") == 1 && host.chat()->findChildren<QPushButton*>("loomAiOpenWorkspaceReview").size() == 1 &&
               control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "expected model answer with exactly one completed review card", 65000);
    verify(!record->isChecked(), "the next conversation turn inherited review");
    inspectReport(host, changes, cold);
    host.capture(QDir(evidence).filePath(cold ? "review-cold-metadata.png" : "review-local-diff.png"));
    control<QPushButton>(host, "loomAiCloseWorkspaceReview")->click();
    if (!cold) {
        submit(host, config["followup"].toString());
        until([&] { return answersWith(host, "42") == 1 && control<QPushButton>(host, "loomAiStop")->isHidden(); },
              "ordinary direct follow-up did not complete", 65000);
    }
    verify(host.chat()->findChildren<QPushButton*>("loomAiOpenWorkspaceReview").size() == 1,
           "ordinary follow-up generated an extra review card");
}
