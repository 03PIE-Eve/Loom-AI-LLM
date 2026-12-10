#include "model_dispatch.hpp"
#include "transcript.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>

using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;
namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

bool completed(Task task)
{
    QElapsedTimer clock;
    clock.start();
    while (!task.isReady() && clock.elapsed() < 45000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    check(task.isReady(), "workflow model operation exceeded deadline");
    return task.tryResult()->hasValue();
}

QByteArray hash(const QByteArray& bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(); }

struct Fixture {
    const QByteArray body = "The synthetic build number is 71290843.";
    Material snapshot{"m", "synthetic.md", QByteArray::fromHex("efbbbf") + body, {}};
    ModelRequest baseline;
    ActionReceipt receipt;
    Fixture()
    {
        snapshot.sha256 = hash(snapshot.bytes);
        baseline.config = {ModelProvider::Vllm, qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b"),
                           QUrl(qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", defaultVllmEndpoint().toString()))};
        baseline.approvedEndpoint = baseline.config.endpoint;
        baseline.materialIds = QStringList{snapshot.id};
        baseline.messages = {{"user", "Extract just the build number from the selected document."}};
        receipt = {ActionReceiptStatus::Completed, "original", "workflow-read", "read_material", "tool-epoch-1",
                   snapshot.id, snapshot.sha256, hash(body), {snapshot.id}, true, true};
    }
    void admit(ModelDispatch& model, const QString& id, bool permitted = true, bool originalApproval = true)
    {
        ModelDispatch::WorkflowTask task{"task", {id, "original"}};
        if (originalApproval) task.priorApprovals["original"].insert("workflow-read");
        model.admit(id, baseline, {snapshot}, permitted ? QSet<QString>{"m"} : QSet<QString>{}, {},
                    "material-workflow", std::move(task));
    }
};

void workflowTimeline()
{
    HistoryTurn turn;
    turn.runId = "r";
    turn.status = "completed";
    turn.text = "final summary";
    QVector<HistoryEvent> events;
    QStringList ids{"workflow.read.started", "workflow.read.reused", "workflow.read.completed",
                    "workflow.summary.started", "workflow.summary.reused", "workflow.summary.completed"};
    for (const auto& id : ids) events.append({0, "t", "r", "progress", "original source: " + id, id});
    events.append({0, "t", "r", "progress", "ordinary model progress", "agent.model.1"});
    const auto projected = projectTranscript({turn}, events);
    check(projected.size() == ids.size() + 2, "workflow steps missing or ordinary model progress projected");
    for (int i = 0; i < ids.size(); ++i)
        check(projected[i+1].kind == loom::ai::ui::Message::Kind::Tool && projected[i+1].detail == events[i].text,
              "persisted workflow label missing");
}

void deliverableProjection()
{
    using loom::ai::ui::DeliverableKind;
    using loom::ai::ui::Message;
    struct Case {
        const char* runId;
        const char* status;
        const char* mode;
        const char* preset;
        const char* body;
        DeliverableKind expected;
    };
    const Case cases[] = {
        {"plan", "completed", "agent", "plan", "- [ ] Draft report", DeliverableKind::Plan},
        {"summary", "completed", "agent", "material-workflow", "# Summary\n\nResult", DeliverableKind::MaterialSummary},
        {"plain-summary", "completed", "agent", "material-workflow", "One sentence", DeliverableKind::MaterialSummary},
        {"direct", "completed", "direct", "", "# Summary\n\nResult", DeliverableKind::None},
        {"non-agent", "completed", "direct", "plan", "- [ ] Draft report", DeliverableKind::None},
        {"other-preset", "completed", "agent", "delegated-review", "# Plan", DeliverableKind::None},
        {"legacy", "completed", "agent", "", "# Summary", DeliverableKind::None},
        {"failed", "failed", "agent", "plan", "Partial plan", DeliverableKind::None},
        {"cancelled", "cancelled", "agent", "material-workflow", "Partial summary", DeliverableKind::None},
        {"running", "running", "agent", "material-workflow", "Draft summary", DeliverableKind::None},
        {"blank", "completed", "agent", "material-workflow", " \n\t", DeliverableKind::None},
        {"", "completed", "agent", "plan", "# Plan", DeliverableKind::None},
    };
    for (const auto& entry : cases) {
        HistoryTurn turn;
        turn.runId = entry.runId;
        turn.status = entry.status;
        turn.mode = entry.mode;
        turn.presetId = entry.preset;
        turn.text = entry.body;
        const auto projected = projectTranscript({turn}, {});
        int deliverables = 0;
        for (const auto& message : projected) {
            if (message.deliverable == DeliverableKind::None) continue;
            ++deliverables;
            check(message.deliverable == entry.expected && message.kind == Message::Kind::Assistant &&
                  message.runId == turn.runId && message.text == turn.text, "incorrect deliverable projection");
        }
        check(deliverables == (entry.expected == DeliverableKind::None ? 0 : 1), "wrong number of deliverables");
    }
}

void boundaries(bool live)
{
    Fixture f;
    std::atomic_int calls{0};
    auto owner = std::make_shared<ModelDispatch>([&](const ModelRequest& request, const Cancelled& stop, const TextDelta& delta) {
        ++calls;
        check(request.messages.first().role == "system" && request.messages.last().role == "user", "wrong workflow model role");
        check(request.materials.size() == 1 && request.materials[0].content.toUtf8() == f.body &&
              request.materials[0].allowModelSend && request.materialIds.isEmpty() && request.tools.isEmpty(),
              "incorrect or duplicate model material");
        if (live) return runModel(request, stop, delta);
        delta("71290843");
        return ModelResult{ModelStatus::Completed, {}, "71290843", {}, TokenCounts{10,2,12}};
    }, nullptr);
    int lookups = 0;
    auto lookup = [&](const QString&, const QString&) { ++lookups; return f.receipt; };
    auto port = materialWorkflow(owner, lookup);
    auto summary = std::make_shared<AgentReply>();
    f.admit(*owner, "original");
    const auto scope = port->scope("original");
    check(scope.hasValue() && scope.value().taskId == "task" && scope.value().material.bytes.isEmpty() &&
          scope.value().material.sha256 == f.snapshot.sha256, "scope did not return metadata");
    check(!completed(owner->generate({"original"}, {}, std::make_shared<ModelReply>())), "ordinary model route accepted workflow");
    auto read = scope.value().material;
    check(!owner->prepare("original", "workflow-read", read).hasValue(), "material prepared without a proposed action");
    check(port->proposeRead("original", "workflow-read").hasValue(), "cannot propose the scoped read");
    check(!port->proposeRead("original", "again").hasValue(), "duplicate workflow proposal accepted");
    check(!owner->prepare("original", "other-action", read).hasValue(), "proposal accepted different action identity");
    auto ticket = owner->prepare("original", "workflow-read", read);
    check(ticket.hasValue() && !owner->checkout("original", "workflow-read", ticket.value()).hasValue(), "owner approval bypass");
    check(!completed(port->summarize("original", "original", "workflow-read", {}, summary)), "premature summary accepted");
    check(owner->approveMaterial("original", "workflow-read", true) && owner->checkout("original", "workflow-read", ticket.value()).hasValue(),
          "approved read did not yield its immutable snapshot");

    auto reject = [&](ActionReceipt edited) {
        const auto original = f.receipt;
        f.receipt = std::move(edited);
        check(!completed(port->summarize("original", "original", "workflow-read", {}, summary)), "invalid receipt admitted");
        f.receipt = original;
    };
    for (auto status : {ActionReceiptStatus::Unknown, ActionReceiptStatus::Absent, ActionReceiptStatus::Awaiting,
                        ActionReceiptStatus::Dispatching, ActionReceiptStatus::Denied, ActionReceiptStatus::Failed,
                        ActionReceiptStatus::Cancelled}) {
        auto invalid = f.receipt; invalid.status = status; reject(invalid);
    }
    auto incorrect = f.receipt; incorrect.references.clear(); reject(incorrect);
    incorrect = f.receipt; incorrect.runId = "unrelated"; reject(incorrect);
    incorrect = f.receipt; incorrect.actionId = "other-read"; reject(incorrect);
    incorrect = f.receipt; incorrect.toolName = "unrelated"; reject(incorrect);
    incorrect = f.receipt; incorrect.harnessApproved = false; reject(incorrect);
    incorrect = f.receipt; incorrect.ownerCheckout = false; reject(incorrect);
    incorrect = f.receipt; incorrect.snapshotSha256 = hash("forged"); reject(incorrect);
    incorrect = f.receipt; incorrect.resultSha256 = hash("forged"); reject(incorrect);
    check(calls == 0, "a failed receipt triggered a model request");
    QString streamed;
    check(completed(port->summarize("original", "original", "workflow-read", [&](const QString& part) {
        check(QThread::currentThread() == owner->thread(), "stream delivered off owner thread");
        streamed += part;
    }, summary)), "valid receipt did not yield a summary");
    check(calls == 1 && summary->references == QStringList{"m"} && streamed.contains("71290843") &&
          summary->text.contains("71290843") && owner->usage("original").completedCalls == 1, "summary lost output, usage or reference");
    check(!completed(port->summarize("original", "original", "workflow-read", {}, summary)), "duplicate summary accepted");

    f.admit(*owner, "no-local-approval", true, false);
    check(!completed(port->summarize("no-local-approval", "original", "workflow-read", {}, summary)), "receipt invented prior owner approval");
    f.admit(*owner, "retry", false);
    check(!completed(port->summarize("retry", "original", "workflow-read", {}, summary)), "receipt bypassed this attempt's endpoint consent");
    owner->release("retry");
    f.admit(*owner, "retry");
    const int previous = lookups;
    check(!completed(port->summarize("retry", "other-task-run", "workflow-read", {}, summary)) && previous == lookups,
          "disclosed unrelated task receipt");
    check(completed(port->summarize("retry", "original", "workflow-read", {}, summary)) && calls == 2,
          "approved retry could not reuse the original completed read");
    f.admit(*owner, "recovered");
    check(!port->proposeRead("recovered", "workflow-read").hasValue(), "reproposed an earlier approved read");
    ModelDispatch::WorkflowTask deniedTask{"task", {"denied", "original"}, {}, {"original"}};
    owner->admit("denied", f.baseline, {f.snapshot}, {"m"}, {}, "material-workflow", deniedTask);
    const auto savedReceipt = f.receipt;
    f.receipt.status = ActionReceiptStatus::Absent;
    check(!port->proposeRead("denied", "workflow-read").hasValue(), "lost Agent checkpoint erased durable owner denial");
    check(!completed(port->summarize("denied", "original", "workflow-read", {}, summary)), "denial became an approved read");
    f.admit(*owner, "fresh", true, false);
    for (auto status : {ActionReceiptStatus::Unknown, ActionReceiptStatus::Dispatching, ActionReceiptStatus::Completed,
                        ActionReceiptStatus::Denied, ActionReceiptStatus::Awaiting, ActionReceiptStatus::Failed,
                        ActionReceiptStatus::Cancelled}) {
        f.receipt.status = status;
        check(!port->proposeRead("fresh", "workflow-read").hasValue(), "a prior action without proven absence was reissued");
    }
    f.receipt.status = ActionReceiptStatus::Absent;
    check(port->proposeRead("fresh", "workflow-read").hasValue(), "pre-dispatch interruption prevented fresh approval");
    check(owner->prepare("fresh", "workflow-read", read).hasValue() && owner->approveMaterial("fresh", "workflow-read", false),
          "could not refuse fresh read");
    f.receipt = savedReceipt;
    check(!completed(port->summarize("fresh", "original", "workflow-read", {}, summary)) && calls == 2,
          "reused older consent after refusal");
    pr::CancellationSource retiring;
    auto retiredPort = materialWorkflow(owner, lookup, retiring.token());
    retiring.requestCancel();
    check(!retiredPort->scope("retry").hasValue(), "retired workflow lookup remained available");
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { workflowTimeline(); deliverableProjection(); boundaries(app.arguments().contains("live")); }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
    return 0;
}
