#pragma once
class QDir;
class QString;
class InstalledHost;

void exerciseReferences(InstalledHost&, const QDir& packages, const QDir& workspace,
                        const QString& model, unsigned short port, const QString& stage);
