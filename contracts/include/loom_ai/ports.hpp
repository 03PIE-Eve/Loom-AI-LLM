#pragma once

#include <plugin_runtime/instance.hpp>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

namespace loom_ai::ports {

inline constexpr char modelKey[] = "loom.ai.model";
inline constexpr char agentKey[] = "loom.ai.agent";
inline constexpr char harnessKey[] = "loom.ai.harness";
inline constexpr char materialsKey[] = "loom.ai.tool.materials";

struct Material {
    QString id;
    QString name;
    QByteArray bytes;
    QByteArray sha256; // Hex digest of the accepted immutable bytes.
};

struct ToolDescription {
    QString name;
    QString generation;
    QJsonObject function; // Provider-neutral JSON schema under 'parameters'.
};

struct PublicUpdate {
    QString id; // Stable for retries of this update, unique within a Run.
    QString kind;
    QString text;
};

struct RunInput {
    QString runId;
    QString prompt;
    QStringList materialIds;
    QVector<Material> snapshots; // Execution data, outside the initial model messages.
    plugin_runtime::CancellationToken cancel;
};

struct AgentReply {
    QString text;
    QStringList references;
};

struct ModelStep {
    QString runId;
    QJsonArray continuation; // Assistant tool_calls and matching tool results after the initial prompt.
    QVector<ToolDescription> tools;
    QStringList referencedMaterials;
    plugin_runtime::CancellationToken cancel;
};

struct ModelReply {
    QString text;
    QJsonArray toolCalls;
};

using Delta = std::function<void(const QString&)>;
using Update = std::function<void(const PublicUpdate&)>;
using Task = plugin_runtime::Task<void>;

// Methods and callbacks enter on the owner's thread. A returned task settles
// after callbacks finish; storage and provider objects remain with their owner.
class ModelPort {
public:
    virtual ~ModelPort() = default;
    virtual Task generate(ModelStep, Delta, std::shared_ptr<ModelReply>) = 0;
};

class AgentPort {
public:
    virtual ~AgentPort() = default;
    virtual Task start(RunInput, Delta, Update, std::shared_ptr<AgentReply>) = 0;
    virtual bool answer(const QString& runId, const QString& actionId, bool allow) = 0;
};

struct ToolAction {
    QString runId;
    QString actionId;
    QString name;
    QString generation;
    QJsonObject arguments;
};

struct ToolReply {
    QString text;
    QStringList references;
};

class HarnessPort {
public:
    virtual ~HarnessPort() = default;
    virtual QVector<ToolDescription> tools() const = 0;
    virtual Task execute(const RunInput&, ToolAction, Update, std::shared_ptr<ToolReply>) = 0;
    virtual bool answer(const QString& runId, const QString& actionId, bool allow) = 0;
};

class MaterialToolPort {
public:
    virtual ~MaterialToolPort() = default;
    virtual ToolDescription describe() const = 0;
    virtual Task read(Material, plugin_runtime::CancellationToken, std::shared_ptr<ToolReply>) = 0;
};
} // namespace loom_ai::ports
