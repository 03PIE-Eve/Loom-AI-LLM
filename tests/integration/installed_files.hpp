#pragma once

class InstalledHost;
class QString;

void exerciseInstalledFiles(InstalledHost& host, const QString& filesPackage, const QString& trial,
                            const QString& evidence, bool reopen);

void exerciseInstalledFileSearch(InstalledHost& host, const QString& currentFiles, const QString& earlierFiles,
                                 const QString& trial, const QString& evidence, bool reopen);
