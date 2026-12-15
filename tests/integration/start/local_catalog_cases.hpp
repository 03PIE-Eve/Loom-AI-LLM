#pragma once

class InstalledHost;
class QDir;
class QString;

void exerciseLocalCatalog(InstalledHost&, const QDir& packages, const QDir& workspace,
                          const QString& model, unsigned short port, bool reopen);
#ifdef LOOM_AI_TEST_SESSION_CATALOG
void verifyCatalogTrial(const QString&);
void exerciseSessionCatalog(InstalledHost&, const QDir&, const QDir&, const QString& stage);
#endif
