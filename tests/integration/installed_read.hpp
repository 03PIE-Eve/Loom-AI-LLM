#pragma once

class InstalledHost;
class QString;

void exerciseAgentWorkspaceRead(InstalledHost& host, const QString& root, const QString& evidence, bool reopen);
void exerciseAgentWorkspaceArtifact(InstalledHost& host, const QString& root, const QString& evidence, const QString& phase);
void exerciseReadArtifactReuse(InstalledHost& host, const QString& root, const QString& evidence, bool reopen);
