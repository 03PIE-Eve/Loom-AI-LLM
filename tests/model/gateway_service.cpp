#include "gateway.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QUuid>
#include <iostream>
#include <stdexcept>

namespace {
using namespace loom_ai;
using namespace loom_ai::ports;

template<class T>
void expect(const plugin_runtime::Task<T>& task, bool success, const char* message)
{
    if (!task.isReady() || task.tryResult()->hasValue() != success) throw std::runtime_error(message);
}

void exercise()
{
    QTemporaryDir directory;
    if (!directory.isValid()) throw std::runtime_error("missing profile");
    Gateway gateway(directory.path(), {});
    ModelRoute route{"test model", "https://example.invalid/v1/chat/completions", false, false, 1};
    expect(gateway.save({route}), false, "accepted remote route");
    expect(gateway.discover(route.endpoint, {}), false, "discovery used remote route");
    route.endpoint = QStringLiteral("http://127.0.0.1:25301/%1/v1/chat/completions")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    expect(gateway.save({route}), true, "save local settings");
    expect(gateway.save({route}), false, "accepted stale editor");
    if (Gateway(directory.path(), {}).current().model != route.model) throw std::runtime_error("lost model");
    GatewayRequest request{route, {{"user", "test"}}};
    expect(gateway.generate(request, {}), false, "accepted stale route");
    request.route = gateway.current();
    request.materials.append({"sample", "test", "http://localhost:25302/v1/chat/completions"});
    expect(gateway.measure(request), false, "measured material for another endpoint");
    request.materials.front().approvedEndpoint = request.route.endpoint;
    request.tools.append({"inspect", "1", {{"name", "inspect"}}});
    expect(gateway.generate(request, {}), false, "included direct bytes in tool request");
    request.materials.clear();
    request.output = GatewayOutput::Plan;
    expect(gateway.generate(request, {}), false, "plan has tools");
    request.output = GatewayOutput::Text;
    request.tools.append(request.tools.front());
    expect(gateway.generate(request, {}), false, "duplicate tool");
    request.tools.removeLast();
    request.continuation.append(QJsonObject{{"role", "tool"}, {"tool_call_id", "orphan"}, {"content", "x"}});
    expect(gateway.generate(request, {}), false, "unpaired tool result");
    request.continuation = {};
    request.tools.clear();
    request.output = GatewayOutput::ConversationTitle;
    request.messages.prepend({"system", "do not forward this"});
    expect(gateway.generate(request, {}), false, "accepted system message for automatic title");
    request.messages.removeFirst();
    request.output = GatewayOutput::Text;
    request.image = GatewayImage{{}, "image/jpeg", route.model, route.endpoint};
    expect(gateway.generate(request, {}), false, "image disabled");
    request.image.reset();
    plugin_runtime::CancellationSource stop;
    request.cancel = stop.token();
    stop.requestCancel();
    expect(gateway.generate(request, {}), false, "sent cancelled request");
    expect(gateway.drain(), true, "idle shutdown");
    request.cancel = {};
    expect(gateway.measure(request), false, "retired service accepted work");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { exercise(); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
