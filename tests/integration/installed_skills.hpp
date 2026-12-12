#pragma once

class InstalledHost;
class QString;

void exerciseInstalledSkills(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen);
void checkStandaloneSkillRouting(InstalledHost& host, const QString& trial);
void exerciseInstalledSkillRouting(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen);
void seedInstalledWorkspaceSearchSkill(InstalledHost& host, const QString& trial);
void checkUnavailableWorkspaceSearchSkill(InstalledHost& host, bool checkDirectAnswer);
void exerciseInstalledWorkspaceSearchSkill(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
