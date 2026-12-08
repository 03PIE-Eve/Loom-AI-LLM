#include "workspace_review_connection.hpp"
#include "workspace_review_metadata.hpp"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <algorithm>

namespace loom_ai {
namespace pr = plugin_runtime;
using namespace ports;
namespace {
constexpr int MaxFiles = 512;
constexpr int SnapshotBytes = 8 * 1024 * 1024;

bool relativeName(const QString& path)
{
    if (path.isEmpty() || path.size() > 4096 || path.contains('\\') || path.contains(':')) return false;
    for (const auto c : path) if (c.unicode() < 32 || c.unicode() == 127) return false;
    for (const auto& part : path.split('/')) if (part.isEmpty() || part == "." || part == "..") return false;
    return true;
}
const char* kindName(WorkspaceReviewKind kind)
{
    switch (kind) {
    case WorkspaceReviewKind::Added: return "added";
    case WorkspaceReviewKind::Modified: return "modified";
    case WorkspaceReviewKind::Removed: return "removed";
    case WorkspaceReviewKind::Unavailable: return "unavailable";
    }
    return nullptr;
}
QJsonObject fileMetadata(const WorkspaceReviewChange& file)
{
    return {{"path",file.relativeFile}, {"kind",kindName(file.kind)}, {"added",file.added},
            {"removed",file.removed}, {"truncated",file.previewTruncated}};
}

void limitMetadata(WorkspaceReviewReport& report)
{
    // Leave space for envelope, timestamps, separators and status in the 512 KiB history event.
    int remaining = 512 * 1024 - 256;
    for (int i = 0; i < report.changes.size(); ++i) {
        remaining -= QJsonDocument(fileMetadata(report.changes.at(i))).toJson(QJsonDocument::Compact).size() + 1;
        if (remaining < 0) {
            report.changes.resize(i);
            report.incomplete = true;
            return;
        }
    }
}
bool safeReport(const WorkspaceReviewReport& report)
{
    if (report.changes.size() > MaxFiles) return false;
    QSet<QString> names;
    qint64 bytes = 0;
    for (const auto& file : report.changes) {
        if (!relativeName(file.relativeFile) || names.contains(file.relativeFile) || !kindName(file.kind) ||
            file.added < 0 || file.removed < 0 || file.lines.size() > 65536) return false;
        names.insert(file.relativeFile);
        for (const auto& line : file.lines) {
            if (line.before < 0 || line.after < 0 || (!line.before && !line.after)) return false;
            bytes += sizeof(line) + 2LL * line.text.size();
            if (bytes > SnapshotBytes) return false;
        }
    }
    return true;
}
}

WorkspaceReviewConnection::WorkspaceReviewConnection(std::function<void()> changed)
    : changed_(std::move(changed)), scheduler_(std::make_shared<pr::qt::QtScheduler>(this)), cache_(8192) {}

bool WorkspaceReviewConnection::available() const { return ref_ && !lifetime_.isCancellationRequested(); }
void WorkspaceReviewConnection::attach(pr::ServiceRef<WorkspaceReviewPort> ref, pr::CancellationToken lifetime)
{
    detach();
    ref_ = std::move(ref);
    lifetime_ = lifetime;
    changed_();
}
void WorkspaceReviewConnection::detach()
{
    for (const auto& weak : active_)
        if (const auto job = weak.lock()) { job->stop.requestCancel(); job->before.reset(); }
    active_.clear();
    ref_.reset();
    changed_();
}
void WorkspaceReviewConnection::invalidate(const QString& workspace)
{
    for (const auto& weak : active_) if (const auto job = weak.lock(); job && job->scope.workspace == workspace) {
        job->stop.requestCancel();
        job->before.reset();
    }
}
WorkspaceReviewConnection::Job WorkspaceReviewConnection::request(const Scope& scope)
{
    auto job = std::make_shared<Capture>();
    job->scope = scope;
    active_.erase(std::remove_if(active_.begin(), active_.end(), [](const auto& weak) { return weak.expired(); }), active_.end());
    if (!available() || active_.size() >= 4) job->stop.requestCancel();
    else active_.append(job);
    return job;
}

void WorkspaceReviewConnection::call(Job job, Invoke invoke, std::function<void(bool)> done)
{
    if (!available() || job->stop.token().isCancellationRequested()) { done(false); return; }
    const auto lifetime = lifetime_;
    ref_->invoke(std::move(invoke)).thenOn(scheduler_, [job, lifetime, done = std::move(done)](const pr::Result<void>& settled) {
        done(settled.hasValue() && !lifetime.isCancellationRequested() && !job->stop.token().isCancellationRequested());
    });
}
void WorkspaceReviewConnection::capture(Job job, std::function<void(std::shared_ptr<Snapshot>)> done)
{
    auto snapshot = std::make_shared<Snapshot>();
    const auto root = job->scope.root;
    call(job, [root, snapshot, token = job->stop.token()](auto& port) { return port.capture(root, {}, token, snapshot); },
         [snapshot, root, done = std::move(done)](bool ok) {
             ok = ok && snapshot->root.path == root.path && snapshot->root.identity == root.identity &&
                 snapshot->relativeDirectory.isEmpty() && snapshot->files.size() <= MaxFiles;
             if (ok) {
                 qint64 size = 0;
                 for (const auto& file : snapshot->files) {
                     size += file.utf8.size();
                     if (!relativeName(file.relativeFile) || size > SnapshotBytes) { ok = false; break; }
                 }
             }
             done(ok ? snapshot : nullptr);
         });
}
void WorkspaceReviewConnection::begin(Job job, std::function<void()> ready)
{
    job->startedAt = QDateTime::currentMSecsSinceEpoch();
    capture(job, [job, ready = std::move(ready)](std::shared_ptr<Snapshot> snapshot) {
        job->before = std::move(snapshot);
        ready();
    });
}
void WorkspaceReviewConnection::end(Job job, std::function<void(std::shared_ptr<Report>)> done)
{
    if (!job->before || job->stop.token().isCancellationRequested()) { done(nullptr); return; }
    auto before = std::move(job->before);
    capture(job, [this, job, before, done = std::move(done)](std::shared_ptr<Snapshot> after) {
        if (!after) { done(nullptr); return; }
        job->endedAt = QDateTime::currentMSecsSinceEpoch();
        auto out = std::make_shared<Report>();
        const bool partial = before->incomplete || after->incomplete;
        call(job, [before, after, out, token = job->stop.token()](auto& port) {
            return port.compare(std::move(*before), std::move(*after), token, out);
        }, [job, out, partial, done](bool ok) {
            if (!ok || !safeReport(*out)) { done(nullptr); return; }
            out->incomplete |= partial;
            limitMetadata(*out);
            done(validWorkspaceReviewMetadata(metadata(out, job->startedAt, job->endedAt)) ? out : nullptr);
        });
    });
}
QString WorkspaceReviewConnection::metadata(const std::shared_ptr<Report>& report, qint64 startedAt, qint64 endedAt)
{
    QJsonArray files;
    bool partial = false;
    if (report) {
        partial = report->incomplete;
        for (const auto& change : report->changes) {
            files.append(fileMetadata(change));
            partial |= change.kind == WorkspaceReviewKind::Unavailable;
        }
    }
    const auto state = !report ? "unavailable" : partial ? "partial" : "complete";
    QJsonObject info{{"state",state},{"files",files}};
    if (report && startedAt > 0 && endedAt >= startedAt) {
        info.insert("startedAtUtcMs", startedAt);
        info.insert("endedAtUtcMs", endedAt);
    }
    return QString::fromUtf8(QJsonDocument(info).toJson(QJsonDocument::Compact));
}
void WorkspaceReviewConnection::remember(const QString& run, std::shared_ptr<const Report> report)
{
    if (!report) return;
    int bytes = 0;
    for (const auto& change : report->changes) {
        bytes += sizeof(change) + 2 * change.relativeFile.size();
        for (const auto& line : change.lines) bytes += sizeof(line) + 2 * line.text.size();
    }
    cache_.insert(run, new std::shared_ptr<const Report>(std::move(report)), qMax(64, (bytes + 1023) / 1024));
}
std::shared_ptr<const WorkspaceReviewConnection::Report> WorkspaceReviewConnection::find(const QString& run) const
{
    const auto* report = cache_.object(run);
    return report ? *report : nullptr;
}
}
