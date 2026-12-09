#pragma once

class InstalledHost;
class QString;

void exerciseInstalledSkills(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen);
void checkStandaloneSkillRouting(InstalledHost& host, const QString& trial);
void exerciseInstalledSkillRouting(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen);
