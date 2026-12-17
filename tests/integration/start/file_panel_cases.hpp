#pragma once

class InstalledHost;
class QDir;
class QString;

void exerciseFilePanel(InstalledHost& host, const QDir& packages, const QDir& workspace,
                       const QString& model, unsigned short port, const QString& stage);
