#pragma once

class InstalledHost;
class QDir;

void exerciseInstalledReportPdf(InstalledHost& host, const QDir& trial, const QDir& evidence, bool reopen);
