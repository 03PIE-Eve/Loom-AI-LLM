#pragma once

class InstalledHost;
class QString;

void selectInstalledWorkspace(InstalledHost& host, const QString& name);
void createInstalledWorkspace(InstalledHost& host, const QString& name);
void chooseInstalledWorkspaceRoot(InstalledHost& host, const QString& directory);
void stageInstalledReviewUpgrade(InstalledHost& host, const QString& oldFiles, const QString& files,
                                const QString& directory, const QString& workspace, const QString& evidence);
void exerciseInstalledWorkspaceReview(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
void stageInstalledMediaUpgrade(InstalledHost& host, const QString& directory, const QString& workspace, const QString& evidence);
void openInstalledFilePanel(InstalledHost& host);
void selectInstalledFile(InstalledHost& host, const QString& name);
void exerciseInstalledMedia(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);

void exerciseInstalledFiles(InstalledHost& host, const QString& filesPackage, const QString& trial,
                            const QString& evidence, bool reopen);
void exerciseInstalledDirectoryReference(InstalledHost& host, const QString& filesPackage, const QString& trial,
                                         const QString& evidence, const QString& phase);

void exerciseInstalledFileSearch(InstalledHost& host, const QString& currentFiles, const QString& earlierFiles,
                                 const QString& trial, const QString& evidence, bool reopen);
