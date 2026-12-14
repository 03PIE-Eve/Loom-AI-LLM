#pragma once

class InstalledHost;
class QDir;
class QString;

void exerciseRetry(InstalledHost&, const QDir& packages, const QDir& workspace, const QString& model,
                   unsigned short port, const QString& stage);
