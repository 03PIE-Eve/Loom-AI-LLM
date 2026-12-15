#pragma once

class InstalledHost;
class QDir;

void exerciseGoals(InstalledHost& host, const QDir& workspace);
void verifyGoalsReopened(InstalledHost& host, const QDir& workspace);
