#pragma once

class InstalledHost;
class QDir;

void exercisePackageUpgrade(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace);
void verifyPackageReopened(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace);
void verifyCompanionsReopened(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace);
/** @brief 验证两个入口和配套一起更新，重开后检查六个实际运行的版本。 */
void exerciseBundleUpgrade(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace,
                           bool reopened);
