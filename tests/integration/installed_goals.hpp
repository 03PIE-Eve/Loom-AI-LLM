#pragma once

class InstalledHost;
class QString;

void seedInstalledGoal(InstalledHost& host);
void exerciseInstalledGoal(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
void exerciseInstalledGoalControl(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
void seedInstalledGoalWorkspaceSearch(InstalledHost& host);
void exerciseInstalledGoalWorkspaceSearch(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
