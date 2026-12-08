#pragma once

#include "history_store.hpp"

namespace loom_ai {
enum class CatalogAction { Rename, Pin, Archive, Branch, CreateWorkspace, RenameWorkspace, RemoveWorkspace, MoveSession };

struct CatalogFilter {
    QString title;
    bool archived = false;
    std::optional<QString> workspace;
};

struct CatalogCommand {
    CatalogAction action;
    QString id;
    QString value;
    bool enabled = false;
};

} // namespace loom_ai
