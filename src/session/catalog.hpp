#pragma once

#include "history_store.hpp"

namespace loom_ai {
enum class CatalogAction { List, Rename, Pin, Archive, Branch };

struct CatalogFilter {
    QString title;
    bool archived = false;
};

struct CatalogCommand {
    CatalogAction action = CatalogAction::List;
    QString id;
    QString title;
    bool enabled = false;
};

struct CatalogPage {
    QVector<HistoryConversation> conversations;
    QString branchedConversationId;
};

// Called by HistoryLane's single worker. The result carries values only, so a
// view can discard an obsolete filter response without retaining the database.
inline CatalogPage applyCatalog(HistoryStore& store, const CatalogFilter& filter, const CatalogCommand& command = {})
{
    CatalogPage page;
    switch (command.action) {
    case CatalogAction::List: break;
    case CatalogAction::Rename: store.renameConversation(command.id, command.title); break;
    case CatalogAction::Pin: store.setPinned(command.id, command.enabled); break;
    case CatalogAction::Archive: store.setArchived(command.id, command.enabled); break;
    case CatalogAction::Branch: page.branchedConversationId = store.branchFrom(command.id, command.title); break;
    }
    page.conversations = store.searchConversations(filter.title, filter.archived);
    return page;
}
} // namespace loom_ai
