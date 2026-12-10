#include "catalog_order.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <algorithm>
#include <limits>

namespace loom_ai {
namespace {

QStringList readOrder(const QJsonValue& value)
{
    QStringList result;
    for (const auto& entry : value.toArray()) {
        const auto id = entry.toString();
        if (!id.isEmpty()) result.append(id);
    }
    return result;
}

QStringList reconciled(const QStringList& previous, const QVector<const HistoryConversation*>& catalog)
{
    QSet<QString> available;
    for (const auto* session : catalog) available.insert(session->id);
    QStringList result;
    QSet<QString> included;
    for (const auto& id : previous) {
        if (!available.contains(id) || included.contains(id)) continue;
        result.append(id);
        included.insert(id);
    }
    const bool seeded = !result.isEmpty();
    for (const auto* session : catalog) {
        if (included.contains(session->id)) continue;
        // Freezing Recent uses the canonical sequence. Later forks can use an existing source as their anchor.
        const int source = seeded && included.contains(session->sourceConversationId)
            ? result.indexOf(session->sourceConversationId) : -1;
        if (source >= 0) result.insert(source, session->id);
        else result.append(session->id);
        included.insert(session->id);
    }
    return result;
}

void sortGroup(QVector<HistoryConversation>& conversations, const QVector<int>& positions, const QStringList& order)
{
    QHash<QString, int> rank;
    for (int index = 0; index < order.size(); ++index) rank.insert(order.at(index), index);
    QVector<HistoryConversation> sorted;
    sorted.reserve(positions.size());
    for (const int position : positions) sorted.append(conversations.at(position));
    constexpr int missing = std::numeric_limits<int>::max();
    std::stable_sort(sorted.begin(), sorted.end(), [&](const auto& a, const auto& b) {
        if (a.pinned != b.pinned) return a.pinned;
        return rank.value(a.id, missing) < rank.value(b.id, missing);
    });
    for (int index = 0; index < positions.size(); ++index) conversations[positions.at(index)] = std::move(sorted[index]);
}

}

SessionCatalogOrder SessionCatalogOrder::fromSettings(const QByteArray& value)
{
    const auto object = QJsonDocument::fromJson(value).object();
    SessionCatalogOrder order;
    if (object.value("version").toInt() != 1 || !object.value("flat").isArray() ||
        !object.value("workspaces").isObject()) return order;
    order.manual_ = true;
    order.flat_ = readOrder(object.value("flat"));
    const auto workspaces = object.value("workspaces").toObject();
    for (auto it = workspaces.constBegin(); it != workspaces.constEnd(); ++it)
        order.groups_.insert(it.key(), readOrder(it.value()));
    return order;
}

QByteArray SessionCatalogOrder::settings() const
{
    if (!manual_) return {};
    QJsonObject workspaces;
    for (auto it = groups_.cbegin(); it != groups_.cend(); ++it)
        workspaces.insert(it.key(), QJsonArray::fromStringList(it.value()));
    return QJsonDocument(QJsonObject{{"version", 1}, {"flat", QJsonArray::fromStringList(flat_)},
                                     {"workspaces", workspaces}}).toJson(QJsonDocument::Compact);
}

QString SessionCatalogOrder::mode() const
{
    return manual_ ? QStringLiteral("manual") : QStringLiteral("recent");
}

void SessionCatalogOrder::startManual(const QVector<HistoryConversation>& catalog)
{
    manual_ = true;
    reconcile(catalog);
}

bool SessionCatalogOrder::reconcile(const QVector<HistoryConversation>& catalog)
{
    if (!manual_) return false;
    QVector<const HistoryConversation*> all;
    all.reserve(catalog.size());
    QHash<QString, QVector<const HistoryConversation*>> byWorkspace;
    for (const auto& session : catalog) {
        all.append(&session);
        byWorkspace[session.workspaceId].append(&session);
    }
    auto flat = reconciled(flat_, all);
    QHash<QString, QStringList> groups;
    for (auto it = byWorkspace.cbegin(); it != byWorkspace.cend(); ++it)
        groups.insert(it.key(), reconciled(groups_.value(it.key()), it.value()));
    if (flat == flat_ && groups == groups_) return false;
    flat_ = std::move(flat);
    groups_ = std::move(groups);
    return true;
}

QVector<HistoryConversation> SessionCatalogOrder::visibleOrder(const QVector<HistoryConversation>& visible, bool flat) const
{
    if (!manual_ || visible.size() < 2) return visible;
    QVector<HistoryConversation> ordered = visible;
    QHash<QString, QVector<int>> positions;
    for (int index = 0; index < visible.size(); ++index)
        positions[flat ? QString{} : visible.at(index).workspaceId].append(index);
    for (auto it = positions.cbegin(); it != positions.cend(); ++it)
        sortGroup(ordered, it.value(), flat ? flat_ : groups_.value(it.key()));
    return ordered;
}

bool SessionCatalogOrder::move(const QVector<HistoryConversation>& visible, bool flat,
                               const QString& source, const QString& target, bool before)
{
    if (!manual_ || source == target || source.isEmpty() || target.isEmpty()) return false;
    const auto find = [&](const QString& id) {
        return std::find_if(visible.cbegin(), visible.cend(), [&](const auto& session) { return session.id == id; });
    };
    const auto fromSession = find(source);
    const auto toSession = find(target);
    if (fromSession == visible.cend() || toSession == visible.cend() || fromSession->pinned != toSession->pinned ||
        (!flat && fromSession->workspaceId != toSession->workspaceId)) return false;
    QSet<QString> peers;
    for (const auto& session : visible)
        if (session.pinned == fromSession->pinned && (flat || session.workspaceId == fromSession->workspaceId)) peers.insert(session.id);
    auto& backing = flat ? flat_ : groups_[fromSession->workspaceId];
    QVector<int> positions;
    QStringList moving;
    for (int index = 0; index < backing.size(); ++index) {
        const auto& id = backing.at(index);
        if (!peers.contains(id)) continue;
        positions.append(index);
        moving.append(id);
    }
    const int from = moving.indexOf(source);
    const int targetIndex = moving.indexOf(target);
    if (from < 0 || targetIndex < 0) return false;
    const int to = targetIndex + (before ? 0 : 1) - (from < targetIndex ? 1 : 0);
    if (from == to) return false;
    moving.move(from, to);
    for (int index = 0; index < positions.size(); ++index) backing[positions.at(index)] = moving.at(index);
    return true;
}

bool SessionCatalogOrder::promotePinned(const QString& id)
{
    if (!manual_) return false;
    const auto promote = [&](QStringList& sequence) {
        const int position = sequence.indexOf(id);
        if (position <= 0) return false;
        sequence.move(position, 0);
        return true;
    };
    bool changed = promote(flat_);
    for (auto& order : groups_) changed = promote(order) || changed;
    return changed;
}

}
