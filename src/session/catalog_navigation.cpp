#include "session_controller.hpp"

#include <QDir>
#include <QSettings>
#include <algorithm>

namespace loom_ai {
namespace {
// The history lane serializes these writes. Creation and branching return the new selection.
QString applyCatalog(HistoryStore& store, const CatalogCommand& command)
{
    switch (command.action) {
    case CatalogAction::Rename: store.renameConversation(command.id, command.value); break;
    case CatalogAction::Pin: store.setPinned(command.id, command.enabled); break;
    case CatalogAction::Archive: store.setArchived(command.id, command.enabled); break;
    case CatalogAction::Branch: return store.branchFrom(command.id, command.value);
    case CatalogAction::CreateWorkspace: return store.createWorkspace(command.value);
    case CatalogAction::RenameWorkspace: store.renameWorkspace(command.id, command.value); break;
    case CatalogAction::RemoveWorkspace: store.removeWorkspace(command.id); break;
    case CatalogAction::MoveSession: store.moveConversation(command.id, command.value); break;
    }
    return {};
}
}

void SessionController::bindCatalog(View* page)
{
    connect(page, &View::sessionRequested, this, [this](const QString& id) {
        jump_.reset();
        load(id);
    });
    connect(page, &View::newSessionRequested, this, [this] {
        jump_.reset();
        if (filter_.archived) {
            ++catalogOrderScope_;
            filter_.archived = false;
            cancelHistorySearch();
            page_->setCatalogFilter(filter_.title, false);
        }
        load({});
    });
    connect(page, &View::workspaceRequested, this, [this](const QString& id, bool all) {
        selectWorkspace(all ? std::nullopt : std::optional<QString>{id});
    });
    connect(page, &View::createWorkspaceRequested, this, [this](const QString& name) {
        catalog({CatalogAction::CreateWorkspace, {}, name});
    });
    connect(page, &View::renameWorkspaceRequested, this, [this](const QString& id, const QString& name) {
        catalog({CatalogAction::RenameWorkspace, id, name});
    });
    connect(page, &View::removeWorkspaceRequested, this, [this](const QString& id) {
        catalog({CatalogAction::RemoveWorkspace, id});
    });
    connect(page, &View::moveSessionRequested, this, [this](const QString& id, const QString& workspace) {
        catalog({CatalogAction::MoveSession, id, workspace});
    });
    connect(page, &View::renameSessionRequested, this, [this](const QString& id, const QString& title) {
        catalog({CatalogAction::Rename, id, title});
    });
    connect(page, &View::pinSessionRequested, this, [this](const QString& id, bool value) {
        catalog({CatalogAction::Pin, id, {}, value});
    });
    connect(page, &View::archiveSessionRequested, this, [this](const QString& id, bool value) {
        catalog({CatalogAction::Archive, id, {}, value});
    });
    connect(page, &View::branchRequested, this, [this](const QString& run) { catalog({CatalogAction::Branch, run}); });
    connect(page, &View::catalogFilterRequested, this, [this](const QString& title, bool archived) {
        if (filter_.archived != archived || filter_.title != title) ++catalogOrderScope_;
        if (filter_.archived != archived) {
            goalAgent_.revoke(selected_);
            revokeWorkspaceSearch();
            cancelHistorySearch();
            page_->closeHistorySearch();
            jump_.reset();
        }
        filter_.archived = archived;
        filter_.title = title;
        load(selected_);
    });
    connect(page, &View::historySearchRequested, this, &SessionController::searchHistory);
    connect(page, &View::indexedHistorySearchRequested, this, &SessionController::setIndexedHistorySearch);
    connect(page, &View::historyHitRequested, this, &SessionController::openSearchHit);
    connect(page, &View::sessionCatalogLayoutRequested, this, [this, page](const QString& mode, const QStringList& collapsed) {
        if (page_ == page) setSessionCatalogLayout(mode, collapsed);
    });
    connect(page, &View::sessionOrderModeRequested, this, [this, page](const QString& mode) {
        if (page_ == page) requestSessionOrder(mode);
    });
    connect(page, &View::sessionReorderRequested, this, [this, page](const QString& source, const QString& target, bool before) {
        if (page_ == page) reorderSession(source, target, before);
    });
}

void SessionController::setSessionCatalogLayout(const QString& mode, QStringList collapsed)
{
    if (!open_ || stopping_ || (mode != "flat" && mode != "workspace" && mode != "tree")) return;
    collapsed.removeDuplicates();
    collapsed.sort();
    const bool groupingChanged = mode != sessionCatalogMode_;
    if (!groupingChanged && collapsed == collapsedWorkspaces_) return;
    ++catalogOrderScope_;
    sessionCatalogMode_ = mode;
    collapsedWorkspaces_ = std::move(collapsed);
    if (page_) page_->setSessionCatalogLayout(sessionCatalogMode_, collapsedWorkspaces_);
    QSettings prefs(QDir(directory_).filePath("models.ini"), QSettings::IniFormat);
    prefs.setValue("catalog/sessionCatalogMode", sessionCatalogMode_);
    prefs.setValue("catalog/collapsedWorkspaces", collapsedWorkspaces_);
    prefs.sync();
    if (prefs.status() != QSettings::NoError) showError(tr("无法保存会话视图设置。"));
    if (groupingChanged && catalogOrder_.manual()) render();
}

bool SessionController::saveCatalogOrder(SessionCatalogOrder order)
{
    QSettings prefs(QDir(directory_).filePath("models.ini"), QSettings::IniFormat);
    if (order.manual()) prefs.setValue("catalog/sessionOrdering", order.settings());
    else prefs.remove("catalog/sessionOrdering");
    prefs.sync();
    if (prefs.status() != QSettings::NoError) {
        showError(tr("无法保存会话排序。"));
        return false;
    }
    catalogOrder_ = std::move(order);
    if (page_) page_->setSessionOrderMode(catalogOrder_.mode());
    return true;
}

void SessionController::requestSessionOrder(const QString& mode)
{
    if (!open_ || stopping_ || (mode != "recent" && mode != "manual")) return;
    const auto request = ++catalogOrderRequest_;
    if (mode == QStringLiteral("recent")) {
        if (catalogOrder_.manual() && saveCatalogOrder({})) render();
        return;
    }
    if (catalogOrder_.manual()) return;
    lane_.post([this, request](HistoryLane::Storage& db) -> HistoryLane::Delivered {
        if (!db) return {};
        const auto catalog = db->catalogConversations();
        return [this, request, catalog] {
            if (!open_ || stopping_ || request != catalogOrderRequest_) return;
            SessionCatalogOrder order;
            order.startManual(catalog);
            if (saveCatalogOrder(std::move(order))) render();
        };
    }, [this, request](const QString& error) {
        if (!stopping_ && request == catalogOrderRequest_) showError(error);
    });
}

void SessionController::reorderSession(const QString& source, const QString& target, bool before)
{
    if (!open_ || !historyReady_ || stopping_ || source.isEmpty() || target.isEmpty() || source == target) return;
    const auto from = std::find_if(conversations_.cbegin(), conversations_.cend(), [&](const auto& item) { return item.id == source; });
    if (from == conversations_.cend()) return;
    const auto flat = sessionCatalogMode_ == "flat";
    const auto samePartition = [flat, pinned = from->pinned, workspace = from->workspaceId](const auto& item) {
        return item.pinned == pinned && (flat || item.workspaceId == workspace);
    };
    QSet<QString> rendered;
    for (const auto& item : conversations_)
        if (samePartition(item)) rendered.insert(item.id);
    if (!rendered.contains(target)) return;
    const auto request = catalogOrderRequest_;
    const auto scopeGeneration = catalogOrderScope_;
    lane_.post([this, request, scopeGeneration, source, target, before, scope = filter_, flat, page = page_,
                rendered = std::move(rendered), samePartition]
               (HistoryLane::Storage& db) -> HistoryLane::Delivered {
        if (!db) return {};
        auto visible = db->searchConversations(scope.title, scope.archived, scope.workspace);
        // A change already queued on the history lane may reveal another row before this query runs.
        visible.erase(std::remove_if(visible.begin(), visible.end(), [&](const auto& item) {
            return !rendered.contains(item.id) || !samePartition(item);
        }), visible.end());
        const auto catalog = db->catalogConversations();
        return [this, request, scopeGeneration, source, target, before, flat, page, visible, catalog] {
            if (!open_ || stopping_ || request != catalogOrderRequest_ || scopeGeneration != catalogOrderScope_ ||
                !page || page != page_) return;
            auto order = catalogOrder_;
            order.startManual(catalog);
            if (order.move(visible, flat, source, target, before) && saveCatalogOrder(std::move(order))) render();
        };
    }, [this, request, scopeGeneration](const QString& error) {
        if (!stopping_ && request == catalogOrderRequest_ && scopeGeneration == catalogOrderScope_) showError(error);
    });
}

void SessionController::selectWorkspace(std::optional<QString> workspace)
{
    if (stopping_ || !open_ || workspace == filter_.workspace) return;
    ++catalogOrderScope_;
    goalAgent_.revoke(selected_);
    revokeWorkspaceSearch();
    cancelHistorySearch();
    if (page_) page_->closeHistorySearch();
    jump_.reset();
    filter_.workspace = std::move(workspace);
    QSettings prefs(QDir(directory_).filePath("models.ini"), QSettings::IniFormat);
    if (filter_.workspace) prefs.setValue("catalog/workspace", *filter_.workspace);
    else prefs.remove("catalog/workspace");
    conversations_.clear();
    load({});
}

void SessionController::catalog(const CatalogCommand& command)
{
    if (!open_ || stopping_) return;
    if (command.action == CatalogAction::RemoveWorkspace) {
        revokeDirectoryReferences({}, command.id);
        revokeHistoryAttachmentReferences({}, command.id);
        revokeQuestionScope({}, command.id);
        workflows_.interrupt({}, command.id);
        teamText_.interrupt({}, command.id);
    }
    if (command.action == CatalogAction::MoveSession || (command.action == CatalogAction::Archive && command.enabled)) {
        revokeDirectoryReferences(command.id);
        revokeHistoryAttachmentReferences(command.id);
        revokeQuestionScope(command.id);
        workflows_.interrupt(command.id);
        teamText_.interrupt(command.id);
    }
    if (command.action == CatalogAction::Archive || command.action == CatalogAction::MoveSession ||
        command.action == CatalogAction::RemoveWorkspace) {
        cancelHistorySearch();
        if (page_) page_->closeHistorySearch();
    }
    if (command.action == CatalogAction::Rename || command.action == CatalogAction::Archive ||
        command.action == CatalogAction::MoveSession) {
        auto title = titleJobs_.find(command.id);
        if (title != titleJobs_.end()) title->stop.requestCancel();
    }
    if (command.action == CatalogAction::Archive && command.enabled) {
        goalAgent_.revoke(command.id);
        revokeWorkspaceSearch({}, command.id);
    }
    if (command.action == CatalogAction::RemoveWorkspace) {
        for (auto& title : titleJobs_)
            if (title.workspace == command.id) title.stop.requestCancel();
        fileReview_.invalidate(command.id);
        revokeWorkspaceSearch(command.id);
    }
    if (command.action == CatalogAction::MoveSession) {
        cancelReviewFor(command.id);
        revokeWorkspaceSearch({}, command.id);
    }
    const auto scopeChanged = command.action == CatalogAction::MoveSession ? goalAgent_.holdSearchScopeChange({}, command.id) :
        command.action == CatalogAction::RemoveWorkspace ? goalAgent_.holdSearchScopeChange(command.id) : std::function<void(bool)>{};
    lane_.post([this, command, scopeChanged, origin = selected_, scope = filter_.workspace, archived = filter_.archived](HistoryLane::Storage& db) {
        const auto original = command.action == CatalogAction::MoveSession ? db->conversation(command.id) : std::nullopt;
        auto created = applyCatalog(*db, command);
        const bool moved = original && original->workspaceId != command.value;
        return [this, created, command, origin, scope, archived, moved, scopeChanged] {
            if (scopeChanged) scopeChanged(moved || command.action == CatalogAction::RemoveWorkspace);
            if (stopping_) return;
            if (moved) goalAgent_.cancelMove(command.id, command.value);
            if (command.action == CatalogAction::RemoveWorkspace) goalAgent_.cancelWorkspaceRemoval(command.id);
            if (command.action == CatalogAction::Pin && command.enabled && catalogOrder_.manual()) {
                auto order = catalogOrder_;
                if (order.promotePinned(command.id)) saveCatalogOrder(std::move(order));
            }
            if (command.action == CatalogAction::RemoveWorkspace && collapsedWorkspaces_.contains(command.id)) {
                auto collapsed = collapsedWorkspaces_;
                collapsed.removeAll(command.id);
                setSessionCatalogLayout(sessionCatalogMode_, std::move(collapsed));
            }
            if (command.action == CatalogAction::RemoveWorkspace && filter_.workspace == command.id) {
                selectWorkspace(QString{});
                return;
            }
            const bool sameScope = filter_.workspace == scope && filter_.archived == archived && origin == selected_;
            if (sameScope && command.action == CatalogAction::CreateWorkspace) {
                selectWorkspace(created);
                return;
            }
            if (sameScope && command.action == CatalogAction::Branch) {
                if (filter_.archived) ++catalogOrderScope_;
                filter_.archived = false;
                if (page_) page_->setCatalogFilter(filter_.title, false);
                load(created);
                return;
            }
            load(selected_);
        };
    }, [this, scopeChanged](const QString& error) {
        if (scopeChanged) scopeChanged(false);
        showError(error);
    });
}

void SessionController::cancelHistorySearch()
{
    historySearchStop_.requestCancel();
    ++searchGeneration_;
    searchHits_.clear();
}

void SessionController::setIndexedHistorySearch(bool enabled)
{
    if (!open_ || stopping_ || indexedHistorySearch_ == enabled) return;
    cancelHistorySearch();
    indexedHistorySearch_ = enabled;
    if (!enabled) {
        lane_.post([](HistoryLane::Storage& db) {
            if (db) db->releaseSearchIndex();
            return HistoryLane::Delivered{};
        }, [this](const QString& error) { showError(error); });
    }
    QSettings prefs(QDir(directory_).filePath("models.ini"), QSettings::IniFormat);
    prefs.setValue("catalog/indexedHistorySearch", enabled);
    prefs.sync();
    if (prefs.status() != QSettings::NoError) showError(tr("无法保存会话搜索设置。"));
}

void SessionController::searchHistory(const QString& request, const QString& text)
{
    cancelHistorySearch();
    if (!open_ || stopping_ || request.isEmpty() || text.simplified().isEmpty()) return;
    historySearchStop_ = plugin_runtime::CancellationSource{};
    const auto generation = searchGeneration_;
    const auto cancelled = [stop = historySearchStop_.token(), lifetime = lifetime_] {
        return stop.isCancellationRequested() || lifetime.isCancellationRequested();
    };
    lane_.post([this, request, text, generation, view = page_, filter = filter_, indexed = indexedHistorySearch_, cancelled]
               (HistoryLane::Storage& db) -> HistoryLane::Delivered {
        if (!db || cancelled()) return {};
        HistoryIndexedSearchResult result;
        if (indexed) result = db->searchIndexedMessages(text, filter.archived, filter.workspace, cancelled);
        else result.hits = db->searchMessages(text, filter.archived, filter.workspace, cancelled);
        if (cancelled()) return {};
        using loom::ai::ui::HistorySearchOrder;
        const auto order = indexed ? (result.ranked ? HistorySearchOrder::Relevance : HistorySearchOrder::LiteralFallback)
                                   : HistorySearchOrder::Recent;
        return [this, view, request, generation, order, hits = std::move(result.hits)] {
            if (stopping_ || !open_ || generation != searchGeneration_ || !view || view != page_) return;
            searchHits_ = hits;
            QVector<loom::ai::ui::HistorySearchHit> items;
            items.reserve(hits.size());
            for (const auto& hit : hits)
                items.append({hit.conversationId, hit.runId, hit.title, hit.snippet, hit.kind == HistorySearchKind::Answer});
            view->setHistorySearchResults(request, items, {}, order);
        };
    }, [this, request, view = page_, generation](const QString& error) {
        if (!stopping_ && open_ && generation == searchGeneration_ && view && view == page_)
            view->setHistorySearchResults(request, {}, error);
    });
}

void SessionController::openSearchHit(const QString& conversation, const QString& run, bool answer)
{
    if (stopping_ || !open_ || !page_) return;
    const auto found = std::any_of(searchHits_.cbegin(), searchHits_.cend(), [&](const HistorySearchHit& hit) {
        return hit.conversationId == conversation && hit.runId == run && (hit.kind == HistorySearchKind::Answer) == answer;
    });
    if (!found) return;
    if (!filter_.title.isEmpty() && std::none_of(conversations_.cbegin(), conversations_.cend(), [&](const auto& item) {
            return item.id == conversation;
        })) {
        ++catalogOrderScope_;
        filter_.title.clear();
        page_->setCatalogFilter({}, filter_.archived);
    }
    // load verifies current archive/group membership and projects only real messages of this Run.
    jump_ = SearchJump{conversation, run, answer};
    load(conversation);
}
}
