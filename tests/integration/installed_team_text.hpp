#pragma once
#include <QString>

class InstalledHost;

void exerciseInstalledTeamText(InstalledHost& host, const QString& phase, const QString& root, const QString& evidence);
#ifdef LOOM_AI_TEST_TEAM_RETIREMENT
void exerciseInstalledTeamRetirement(InstalledHost& host, const QString& phase, const QString& root, const QString& evidence);
#endif
