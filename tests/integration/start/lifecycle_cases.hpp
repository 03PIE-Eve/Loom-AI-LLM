#pragma once

class InstalledHost;
class QDir;
class QString;

/** @brief 在三包与可选压缩两种环境下验证运行和界面各自的生命周期。 */
void exerciseLifecycle(InstalledHost& host, bool minimal);
void exerciseMeasuredAttachments(InstalledHost& host, const QDir& packages, const QDir& workspace, const QString& model,
                                 unsigned short port, const QString& stage);
