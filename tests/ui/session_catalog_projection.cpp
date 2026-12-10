#include "session_catalog_projection.hpp"

#include <iostream>
#include <stdexcept>

using namespace loom::ai::ui;

namespace {

void check(bool condition, const char* description)
{
    if (!condition) throw std::runtime_error(description);
}

void registeredParents()
{
#ifdef Q_OS_WIN
    const QVector<CatalogWorkspace> workspaces{
        {"volume", "C:/"}, {"project", "C:/Projects/"}, {"api", "C:/Projects/Api"},
        {"server", "c:\\projects\\Api\\old\\..\\Server\\"}, {"peer", "C:/Projects/Apiary"},
        {"other-volume", "D:/Projects/Api"}, {"unassigned", {}},
    };
#else
    const QVector<CatalogWorkspace> workspaces{
        {"volume", "/"}, {"project", "/Projects/"}, {"api", "/Projects/Api"},
        {"server", "/Projects/Api/old/../Server/"}, {"peer", "/Projects/Apiary"},
        {"other-volume", "/unrelated/Projects/Api"}, {"unassigned", {}},
    };
#endif
    const auto parents = workspaceCatalogParents(workspaces);
    check(parents.value("server") == "api", "use the nearest registered ancestor");
    check(parents.value("api") == "project" && parents.value("project") == "volume", "honor the volume root");
    check(parents.value("peer") == "project", "directory name prefixes must not drive nesting");
    check(!parents.contains("volume") && !parents.contains("unassigned"), "rootless groups have no parent");
#ifdef Q_OS_WIN
    check(!parents.contains("other-volume"), "drive paths must stay on their own volume");
#else
    check(parents.value("other-volume") == "volume", "unrelated POSIX paths use their registered root only");
#endif

    auto removed = workspaces;
    removed.removeAt(2);
    check(workspaceCatalogParents(removed).value("server") == "project", "removing a registration reveals the next ancestor");
}

void equalRoots()
{
#ifdef Q_OS_WIN
    const auto directory = QStringLiteral("C:/Code/");
    const auto alias = QStringLiteral("c:\\code\\.");
#else
    const auto directory = QStringLiteral("/Code/");
    const auto alias = QStringLiteral("/Code/.");
#endif
    const auto parents = workspaceCatalogParents({{"first", directory}, {"alias", alias}, {"child", directory + "Kit"}});
    check(parents.size() == 1 && parents.value("child") == "first", "equal roots are peers and the first registration owns descendants");
    const auto changed = workspaceCatalogParents({{"alias", alias}, {"first", directory}, {"child", directory + "Kit"}});
    check(changed.size() == 1 && changed.value("child") == "alias", "ties follow input registration order");
}

void malformedRoots()
{
#ifdef Q_OS_WIN
    auto withNull = QStringLiteral("C:/Projects");
    withNull.append(QChar::Null);
    const auto parents = workspaceCatalogParents({
        {"volume", "C:/"}, {"drive-relative", "C:Projects"}, {"drive-current", "/Projects"},
        {"escape-drive", "C:/../Projects"}, {"relative", "Projects/Api"}, {"nul", withNull},
        {"device", "//?/C:/Projects"}, {"bad-component", "C:/Projects/invalid:stream"},
        {"unc", "//Machine/Share"}, {"share-relative", "//Machine"},
        {"share-escape", "//Machine/Share/../Other"}, {"other-share", "//Machine/Shared/Child"},
        {"other-server", "//Machines/Share/Child"}, {"pipe", "//Machine/pipe/Child"},
        {"unc-child", "\\\\MACHINE\\share\\Reports\\2026\\"},
    });
    check(parents.size() == 1 && parents.value("unc-child") == "unc", "UNC ancestry is confined to one valid share");
#else
    auto withNull = QStringLiteral("/Projects");
    withNull.append(QChar::Null);
    const auto parents = workspaceCatalogParents({{"volume", "/"}, {"escape", "/../Projects"}, {"relative", "Projects/Api"},
                                                  {"nul", withNull}, {"ordinary", "/Projects/Api"}});
    check(parents.size() == 1 && parents.value("ordinary") == "volume", "relative and escaping roots are ignored");
#endif
}

}

int main()
{
    try {
        registeredParents();
        equalRoots();
        malformedRoots();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
