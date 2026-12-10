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
            filter_.archived = false;
            ++searchGeneration_;
            searchHits_.clear();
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
        if (filter_.archived != archived) {
            goalAgent_.revoke(selected_);
            revokeWorkspaceSearch();
            ++searchGeneration_;
            searchHits_.clear();
            jump_.reset();
        }
        filter_.archived = archived;
        filter_.title = title;
        load(selected_);
    });
    connect(page, &View::historySearchRequested, this, &SessionController::searchHistory);
    connect(page, &View::historyHitRequested, this, &SessionController::openSearchHit);
}

void SessionController::selectWorkspace(std::optional<QString> workspace)
{
    if (stopping_ || !open_ || workspace == filter_.workspace) return;
    goalAgent_.revoke(selected_);
    revokeWorkspaceSearch();
    ++searchGeneration_;
    searchHits_.clear();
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
        goalAgent_.revoke(command.id);
        cancelReviewFor(command.id);
        revokeWorkspaceSearch({}, command.id);
    }
    lane_.post([this, command, origin = selected_, scope = filter_.workspace, archived = filter_.archived](HistoryLane::Storage& db) {
        auto created = applyCatalog(*db, command);
        return [this, created, command, origin, scope, archived] {
            if (stopping_) return;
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
                filter_.archived = false;
                if (page_) page_->setCatalogFilter(filter_.title, false);
                load(created);
                return;
            }
            load(selected_);
        };
    }, [this](const QString& error) { showError(error); });
}

void SessionController::searchHistory(const QString& request, const QString& text)
{
    const auto generation = ++searchGeneration_;
    searchHits_.clear();
    if (!open_ || stopping_ || request.isEmpty() || text.simplified().isEmpty()) return;
    lane_.post([this, request, text, generation, view = page_, filter = filter_](HistoryLane::Storage& db) {
        auto hits = db->searchMessages(text, filter.archived, filter.workspace);
        return [this, view, request, generation, hits] {
            if (stopping_ || generation != searchGeneration_ || !view || view != page_) return;
            searchHits_ = hits;
            QVector<loom::ai::ui::HistorySearchHit> items;
            for (const auto& hit : hits)
                items.append({hit.conversationId, hit.runId, hit.title, hit.snippet, hit.kind == HistorySearchKind::Answer});
            view->setHistorySearchResults(request, items);
        };
    }, [this, request, view = page_, generation](const QString& error) {
        if (generation == searchGeneration_ && view && view == page_) view->setHistorySearchResults(request, {}, error);
    });
}

void SessionController::openSearchHit(const QString& conversation, const QString& run, bool answer)
{
    if (stopping_ || !open_ || !page_) return;
    const auto found = std::any_of(searchHits_.cbegin(), searchHits_.cend(), [&](const HistorySearchHit& hit) {
        return hit.conversationId == conversation && hit.runId == run && (hit.kind == HistorySearchKind::Answer) == answer;
    });
    if (!found) return;
    // load verifies current archive/group membership and projects only real messages of this Run.
    jump_ = SearchJump{conversation, run, answer};
    load(conversation);
}
}
