#pragma once
class InstalledHost;
class QDir;
class QString;
void verifySkillTrial(const QString& path);
void exerciseSkillMenu(InstalledHost&, const QDir&, const QDir&, const QString&, unsigned short, const QString&);
