#pragma once

class InstalledHost;
class QDir;
class QString;

void exerciseWorkspaceQuery(InstalledHost&, const QDir& packages, const QDir& profile,
                            const QString& model, unsigned short port, bool reopening);
