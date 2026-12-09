#pragma once

class InstalledHost;
class QString;

void seedAgentWorkspaceSearch(InstalledHost& host);
void exerciseAgentWorkspaceSearch(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
