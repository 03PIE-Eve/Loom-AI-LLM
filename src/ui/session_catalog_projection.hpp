#pragma once

#include <QHash>
#include <QString>
#include <QVector>

namespace loom::ai::ui {

struct CatalogWorkspace {
    QString id;
    QString rootPath;
};

// Equal roots are peers. Where several registrations share an ancestor root,
// its first registration in input order owns the descendant in the tree.
QHash<QString, QString> workspaceCatalogParents(const QVector<CatalogWorkspace>& workspaces);

}
