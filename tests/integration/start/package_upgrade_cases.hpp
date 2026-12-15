#pragma once

class InstalledHost;
class QDir;

void exercisePackageUpgrade(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace);
void verifyPackageReopened(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace);
void verifyCompanionsReopened(InstalledHost& host, const QDir& previous, const QDir& packages, const QDir& workspace);
