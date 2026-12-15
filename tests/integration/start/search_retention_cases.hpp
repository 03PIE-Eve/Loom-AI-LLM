#pragma once

class InstalledHost;
class QDir;
class QString;

void exerciseSearchRetention(InstalledHost&, const QDir& packages, const QDir& profile,
                             const QString& model, unsigned short port, const QString& stage);
