#include "model_dispatch.hpp"
#include "transcript.hpp"
#include <plugin_runtime/kernel.hpp>
#include <plugin_runtime/qt/scheduler.hpp>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;
namespace pr = plugin_runtime;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<class T> bool ok(const pr::Task<T>& task)
{
    QElapsedTimer timer;
    timer.start();
    while (!task.isReady() && timer.elapsed() < 65000) { QCoreApplication::processEvents(); QThread::msleep(2); }
    check(task.isReady(), "route timeout");
    return task.tryResult()->hasValue();
}
QJsonObject fn(QString name, QString args)
{
    return {{"id","call-1"},{"type","function"},{"function",QJsonObject{{"name",name},{"arguments",args}}}};
}
void run(bool live)
{
    const QString instructions = "Summarize the sample in one short sentence, preserving its color.";
    const auto token = skillPresetId("loom.summary","1.0.0",QString(64,'a'),instructions);
    const auto other = skillPresetId("loom.other","2.0.0",QString(64,'b'),"Other instructions.");
    const auto directory = routeDirectory({{token,"Summary (1.0.0)"},{other,"Other (2.0.0)"}});
    check(directory.size() == 2 && directory.first().name == "loom.summary@1.0.0" &&
          routeDirectory({{token,"C:/private/local.txt"}}).isEmpty() && routeDirectory({{token,"/home/private.txt"}}).isEmpty() &&
          routeDirectory({{token,"summary"},{token,"duplicate"}}).isEmpty(), "private or duplicate directory entry accepted");
    const QString prompt = "Call the skill function with name loom.summary@1.0.0 to summarize the sample. Sample: two boxes are blue.";
    ModelRequest base;
    base.config = {ModelProvider::Vllm, "qwen35-4b", defaultVllmEndpoint()};
    base.approvedEndpoint = base.config.endpoint;
    base.messages = {{"system","OLD PRIVILEGED SYSTEM"},{"assistant","OLD ANSWER"},{"user",prompt}};
    base.materials = {{"PRIVATE ATTACHMENT","PRIVATE BODY",true}};
    base.materialIds = QStringList{"PRIVATE-ID"};
    base.tools.append(fn("old-tool","{}"));
    const auto args = QStringLiteral(R"({"name":"loom.summary@1.0.0"})");
    const auto selected = fn("skill",args);
    std::atomic_int count = 0;
    ModelResult response{ModelStatus::Completed, {}, "intermediate text", {selected}, TokenCounts{3,2,5}};
    bool available = true;
    auto endpoint = [&](const ModelRequest& request, const Cancelled& stop, const TextDelta& stream) {
        ++count;
        check(request.config.endpoint == base.config.endpoint && request.approvedEndpoint == base.approvedEndpoint &&
              request.messages.size() == 2 && request.messages[0].role == "system" && request.messages[1].role == "user" &&
              request.messages[1].content == prompt && request.materials.isEmpty() && request.materialIds.isEmpty(), "wire leaked history or materials");
        const QString system = request.messages[0].content;
        if (request.tools.isEmpty()) {
            check(system.endsWith(instructions) && !system.contains("loom.other") && !system.contains("OLD"), "wrong apply instructions");
        } else {
            check(system.contains("Summary (1.0.0)") && system.contains("loom.other@2.0.0") && !system.contains(token) &&
                  !system.contains(instructions) && !system.contains("OLD"), "private data in choose");
            const auto tool = request.tools[0].toObject().value("function").toObject();
            const auto params = tool.value("parameters").toObject();
            check(request.tools.size() == 1 && tool.value("name") == "skill" && params.value("required") == QJsonArray{"name"} &&
                  !params.value("additionalProperties").toBool(true) && params.value("properties").toObject().value("name").toObject().value("enum") ==
                  QJsonArray{"loom.summary@1.0.0","loom.other@2.0.0"}, "wrong routing schema");
        }
        if (live) return runModel(request,stop,stream);
        stream("UNVERIFIED CHUNK");
        return response;
    };
    auto owner = std::make_shared<ModelDispatch>(endpoint,nullptr);
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::Kernel kernel(scheduler);
    auto h = kernel.services().stage<SkillRoutingPort>({skillRoutingKey},owner).value();
    check(h.publish().hasValue(),"routing publication");
    auto ref = kernel.services().find<SkillRoutingPort>({skillRoutingKey}).value();
    QStringList decisions;
    auto admit = [&](const QString& id, QString preset = "skill-routing", pr::CancellationToken cancel = {}) {
        owner->admit(id,base,{}, {},cancel,preset,{}, {}, {directory,[&] { return available; },[&](const QString& choice) { decisions.append(choice); }});
    };
    QString delta;
    auto output = std::make_shared<ModelReply>();
    auto choose = [&](QString id, QVector<SkillRouteChoice> provided, pr::CancellationToken stop = {}) {
        return ref.invoke([&](auto& p) { return p.choose(id,provided,stop,[&](const QString& text){ delta += text; },output); });
    };
    auto apply = [&](QString id, QString selected, QString body, pr::CancellationToken stop = {}) {
        return ref.invoke([&](auto& p) { return p.apply(id,selected,body,stop,[&](const QString& text){ delta += text; },output); });
    };
    admit("run");
    admit("ordinary","materials");
    check(!ok(choose("ordinary",directory)) && !ok(choose("missing",directory)) &&
          !ok(owner->generate({"run"},{},output)) && !ok(owner->plan("run",{},std::make_shared<PlanReply>())), "escaped scope");
    auto forged = directory; forged[0].label = "private substituted title";
    check(!ok(choose("run",forged)) && !ok(apply("run",token,instructions)) && count == 0, "unapproved request reached endpoint");
    check(ok(choose("run",directory)), "routing choose failed");
    check(output->toolCalls.size() == 1 && output->text.isEmpty() && delta.isEmpty() && decisions == QStringList{token},
          "tool choice missing exact token or exposed intermediate text");
    check(!ok(choose("run",directory)) && !ok(apply("run",other,"Other instructions.")) &&
          !ok(apply("run",token,"changed instructions")) && count == 1, "replay or wrong activation admitted");
    response = {ModelStatus::Completed, {}, "blue", {}, TokenCounts{5,1,6}};
    check(ok(apply("run",token,instructions)) && !ok(apply("run",token,instructions)) &&
          !output->text.trimmed().isEmpty() && delta == output->text && output->toolCalls.isEmpty() &&
          owner->matchesRoutedAnswer("run",{output->text,{}}) && !owner->matchesRoutedAnswer("run",{"same run wrong answer",{}}) &&
          owner->usage("run").completedCalls == 2, "wrong routed final answer");
    if (!live) {
        admit("direct");
        check(ok(choose("direct",directory)) && decisions.last().isEmpty() && !ok(apply("direct",token,instructions)) &&
              owner->matchesRoutedAnswer("direct",{"blue",{}}), "direct answer got tool authority");
        const QVector<QJsonArray> bad{{fn("other",args)}, {fn("skill","{}")}, {fn("skill",R"({"name":"loom.unpublished@1"})")},
            {fn("skill",R"({"name":"loom.summary@1.0.0","other":1})")},
            {fn("skill",R"({"name":"loom.other@2.0.0","name":"loom.summary@1.0.0"})")}, {selected,selected}};
        int index = 0;
        const auto decisionsBefore = decisions.size();
        for (const auto& calls : bad) {
            const auto id = QString("bad-%1").arg(++index);
            admit(id);
            response = {ModelStatus::Completed,{},"not a fallback",calls};
            check(!ok(choose(id,directory)) && !ok(choose(id,directory)) && !ok(apply(id,token,instructions)) &&
                  decisions.size() == decisionsBefore, "invalid call retried, downgraded or activated");
        }
        response = {ModelStatus::Completed,{}, {},{selected}};
        admit("bad-apply");
        check(ok(choose("bad-apply",directory)) && !ok(apply("bad-apply",token,instructions)) &&
              !ok(apply("bad-apply",token,instructions)), "skill application accepted a nested tool");
        admit("revoked");
        check(ok(choose("revoked",directory)), "test revoked choice");
        available = false;
        const auto before = count.load();
        check(!ok(apply("revoked",token,instructions)), "revoked activation");
        available = true;
        check(!ok(apply("revoked",token,instructions)) && count == before, "reinstalled skill revived revoked stage");
        pr::CancellationSource cancel;
        admit("cancelled","skill-routing",cancel.token());
        cancel.requestCancel();
        check(!ok(choose("cancelled",directory)) && count == before, "cancelled choice invoked model");
    }
    check(ok(owner->shutdown()) && ok(kernel.close()),"route retained service lease");
}
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc,argv);
    try { run(app.arguments().contains("live")); return 0; }
    catch(const std::exception& error) { std::fprintf(stderr,"%s\n",error.what()); return 1; }
}
