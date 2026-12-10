#pragma once

#include <loom_ai/workspace_files.hpp>
#include <QStringList>

namespace loom::ai::ui {

struct WorkspaceDirectoryReference {
    QString workspace;
    loom_ai::ports::WorkspaceRoot root;
    QString relative;
};

inline bool isWorkspaceDirectoryPath(const QString& relative, bool allowEmpty = false)
{
    if (relative.isEmpty()) return allowEmpty;
    const auto parts = relative.split('/');
    for (const auto& part : parts) {
        if (part.isEmpty() || part == "." || part == "..") return false;
        for (const auto ch : part) {
            if (ch.category() == QChar::Other_Control || ch.category() == QChar::Separator_Line ||
                ch.category() == QChar::Separator_Paragraph || QStringView(u"\\\":*?<>|").contains(ch)) return false;
        }
    }
    return true;
}

inline QString directoryReferenceText(const QString& relative, bool drill = false, bool quoted = false)
{
    if (!isWorkspaceDirectoryPath(relative, drill)) return {};
    for (const auto ch : relative)
        if (ch.isSpace()) { quoted = true; break; }
    QString text = quoted ? QStringLiteral("@\"") : QStringLiteral("@");
    if (!relative.isEmpty()) text += relative + '/';
    if (quoted && !drill) text += '"';
    return text;
}

} // namespace loom::ai::ui
