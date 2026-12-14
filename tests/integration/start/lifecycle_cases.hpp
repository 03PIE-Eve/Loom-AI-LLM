#pragma once

class InstalledHost;
class QDir;
class QString;

void exerciseLifecycle(InstalledHost& host);
void exerciseMeasuredAttachments(InstalledHost& host, const QDir& packages, const QDir& workspace, const QString& model,
                                 unsigned short port, const QString& stage);
