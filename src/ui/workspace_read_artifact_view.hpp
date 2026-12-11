#pragma once

#include <QByteArray>
#include <QString>

namespace loom::ai::ui {

struct WorkspaceReadArtifactReference {
    QString conversation, run, workspace, name;
    QByteArray fileSha256;
    bool archived = false;
    quint64 routeRevision = 0;

    bool operator==(const WorkspaceReadArtifactReference& other) const
    {
        return conversation == other.conversation && run == other.run && workspace == other.workspace && name == other.name &&
            fileSha256 == other.fileSha256 && archived == other.archived && routeRevision == other.routeRevision;
    }
};

struct WorkspaceReadArtifactExcerpt {
    WorkspaceReadArtifactReference source;
    int start = 0, length = 0;
    QByteArray selectionSha256;

    bool operator==(const WorkspaceReadArtifactExcerpt& other) const
    {
        return source == other.source && start == other.start && length == other.length && selectionSha256 == other.selectionSha256;
    }

    /** Revalidates the source and returns only the approved UTF-16 selection. */
    QString textFrom(const QByteArray& utf8) const;
};

} // namespace loom::ai::ui
