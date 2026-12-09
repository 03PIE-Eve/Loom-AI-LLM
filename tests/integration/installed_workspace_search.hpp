#pragma once

class InstalledHost;
class QString;

void seedAgentWorkspaceSearch(InstalledHost& host);
void exerciseAgentWorkspaceSearch(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
void exerciseAgentWorkspaceQuery(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen);
