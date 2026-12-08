#pragma once

class InstalledHost;
class QString;

void exerciseInstalledFiles(InstalledHost& host, const QString& filesPackage, const QString& trial,
                            const QString& evidence, bool reopen);
