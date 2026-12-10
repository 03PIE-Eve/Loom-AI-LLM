#include "session_catalog_projection.hpp"

#include <QDir>
#include <QStringList>
#include <optional>

namespace loom::ai::ui {
namespace {

struct RegisteredRoot {
    QString key;
    int volumeLength;
};

#ifdef Q_OS_WIN
bool ordinaryComponent(const QString& name)
{
    if (name.isEmpty() || name.size() > 255 || name.endsWith('.') || name.endsWith(' ')) return false;
    static const auto reserved = QStringLiteral("<>:\"\\|?*");
    for (const auto character : name)
        if (character.unicode() < 32 || reserved.contains(character)) return false;
    return true;
}
#endif

// Project registered workspace paths without probing directories. Resolve path
// components lexically and keep traversal within the original volume or share.
std::optional<RegisteredRoot> registeredRoot(const QString& path)
{
    if (path.contains(QChar::Null) || !path.isValidUtf16()) return {};
    const auto normalized = QDir::fromNativeSeparators(path);
    const auto parts = normalized.split('/');
    QString volume;
    int firstDirectory;
#ifdef Q_OS_WIN
    if (normalized.startsWith("//")) {
        if (parts.size() < 4 || !ordinaryComponent(parts.at(2)) || !ordinaryComponent(parts.at(3))) return {};
        const auto share = parts.at(3).toCaseFolded();
        if (share == "pipe" || share == "mailslot") return {};
        volume = "//" + parts.at(2) + '/' + parts.at(3);
        firstDirectory = 4;
    } else {
        const auto& drive = parts.constFirst();
        if (parts.size() < 2 || drive.size() != 2 || drive.at(1) != ':') return {};
        const auto letter = drive.at(0).toLower();
        if (letter < 'a' || letter > 'z') return {};
        volume = drive;
        firstDirectory = 1;
    }
#else
    if (!normalized.startsWith('/')) return {};
    volume = QStringLiteral("/");
    firstDirectory = 1;
#endif

    QStringList directories;
    for (int i = firstDirectory; i < parts.size(); ++i) {
        const auto& part = parts.at(i);
        if (part.isEmpty() || part == ".") continue;
        if (part == "..") {
            if (directories.isEmpty()) return {};
            directories.removeLast();
            continue;
        }
#ifdef Q_OS_WIN
        if (!ordinaryComponent(part)) return {};
#endif
        directories.append(part);
    }
#ifdef Q_OS_WIN
    volume = volume.toCaseFolded();
#endif
    const int volumeLength = volume.size();
    if (directories.isEmpty()) return RegisteredRoot{volume, volumeLength};
    if (!volume.endsWith('/')) volume += '/';
    auto suffix = directories.join('/');
#ifdef Q_OS_WIN
    suffix = suffix.toCaseFolded();
#endif
    return RegisteredRoot{volume + suffix, volumeLength};
}

}

QHash<QString, QString> workspaceCatalogParents(const QVector<CatalogWorkspace>& workspaces)
{
    QHash<QString, RegisteredRoot> roots;
    QHash<QString, QString> firstWorkspaceAtRoot;
    for (const auto& workspace : workspaces) {
        if (workspace.id.isEmpty() || roots.contains(workspace.id)) continue;
        const auto root = registeredRoot(workspace.rootPath);
        if (!root) continue;
        roots.insert(workspace.id, *root);
        if (!firstWorkspaceAtRoot.contains(root->key)) firstWorkspaceAtRoot.insert(root->key, workspace.id);
    }

    QHash<QString, QString> result;
    for (auto item = roots.cbegin(); item != roots.cend(); ++item) {
        const auto& root = item.value();
        auto ancestor = root.key;
        while (ancestor.size() > root.volumeLength) {
            ancestor.truncate(qMax(root.volumeLength, ancestor.lastIndexOf('/')));
            const auto match = firstWorkspaceAtRoot.constFind(ancestor);
            if (match == firstWorkspaceAtRoot.cend()) continue;
            result.insert(item.key(), *match);
            break;
        }
    }
    return result;
}

}
