#include "catalog_order.hpp"

#include <cstdio>
#include <stdexcept>

namespace {
using loom_ai::HistoryConversation;
using loom_ai::SessionCatalogOrder;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

HistoryConversation conversation(const QString& id, const QString& group, bool pinned = false,
                                 bool archived = false, const QString& source = {})
{
    HistoryConversation result;
    result.id = id;
    result.workspaceId = group;
    result.pinned = pinned;
    result.archived = archived;
    result.sourceConversationId = source;
    return result;
}

QStringList ids(const QVector<HistoryConversation>& conversations)
{
    QStringList result;
    for (const auto& item : conversations) result.append(item.id);
    return result;
}
}

int main()
{
    try {
        const auto pin = conversation("pin", "group-one", true);
        const auto otherPin = conversation("other-pin", "group-two", true);
        const auto a = conversation("a", "group-one");
        const auto archived = conversation("archived", "group-one", false, true);
        const auto b = conversation("b", "group-one");
        const auto c = conversation("c", "group-one");
        const auto d = conversation("d", "group-two");
        const auto ungrouped = conversation("ungrouped", {});
        QVector<HistoryConversation> catalog{pin, otherPin, a, archived, b, c, d, ungrouped};
        SessionCatalogOrder order;
        require(order.mode() == "recent" && order.settings().isEmpty(), "default Recent order");
        order.startManual(catalog);
        require(order.manual() && ids(order.visibleOrder(catalog, true)) == ids(catalog), "freeze the recent order");
        require(order.move({a, c}, true, "c", "a", true), "move pair under title filter");
        require(ids(order.visibleOrder(catalog, true)) == QStringList{"pin", "other-pin", "c", "archived", "b", "a", "d", "ungrouped"},
                "filtered move preserves both archived and title-hidden positions");
        require(!order.move(catalog, false, "a", "d", false) && !order.move(catalog, true, "a", "pin", true),
                "workspace and pinned partitions reject inappropriate moves");
        require(order.move({a, b, c}, false, "b", "a", true), "reorder within one workspace");
        require(ids(order.visibleOrder({pin, a, archived, b, c}, false)) == QStringList{"pin", "b", "archived", "a", "c"},
                "a workspace saves its separate order");
        require(ids(order.visibleOrder({a, b, c}, true)) == QStringList{"c", "b", "a"}, "flat order is independent");
        require(order.promotePinned("b"), "pin promotes existing manual position");
        catalog[4].pinned = true;
        require(ids(order.visibleOrder(catalog, true)).first() == "b", "new pin leads existing pins");

        auto reopened = SessionCatalogOrder::fromSettings(order.settings());
        require(reopened.manual() && reopened.settings() == order.settings() && !reopened.reconcile(catalog),
                "stable complete save, reload, and reconciliation");
        require(reopened.move({a, c}, true, "c", "a", false), "move after the target under a filter");
        require(ids(reopened.visibleOrder(catalog, true)) == QStringList{"b", "pin", "other-pin", "a", "archived", "c", "d", "ungrouped"},
                "move-after leaves invisible records in place");

        catalog.prepend(conversation("new-ask", "group-two"));
        catalog.prepend(conversation("fork", "group-two", false, false, "d"));
        require(reopened.reconcile(catalog), "new rows are added to complete sequences");
        const auto full = ids(reopened.visibleOrder(catalog, true));
        require(full.indexOf("fork") + 1 == full.indexOf("d") && full.last() == "new-ask",
                "fork anchors before source and new question appends in Manual");
        require(!SessionCatalogOrder::fromSettings("{\"version\":2}").manual(), "unknown preference version uses Recent");
        SessionCatalogOrder reset;
        reset.startManual(catalog);
        require(ids(reset.visibleOrder(catalog, true)).first() == "pin", "new freeze uses canonical order within pinned partition");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
