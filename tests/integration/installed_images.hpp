#pragma once

#include "installed_host.hpp"

void exerciseInstalledImages(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen);
void exerciseInstalledHistoryImageReuse(InstalledHost& host, const QString& trial, const QString& evidence,
                                        const QString& phase);
