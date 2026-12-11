#pragma once

class InstalledHost;
class QDir;

void exerciseInstalledDiagnosticCodes(InstalledHost& host, const QDir& trial, bool reopen);
void exerciseInstalledDiagnosticCodesWithoutOutput(InstalledHost& host);
