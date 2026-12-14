#pragma once
#include "../installed_host.hpp"

class QDir;

InstalledHost::OutputSupport diagnosticOutput(const QString& workspace, const QString& stage);
void exerciseDiagnostics(InstalledHost&, const QDir& packages, const QDir& workspace,
                         const QString& model, unsigned short port, const QString& stage);
