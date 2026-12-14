#pragma once

class InstalledHost;
class QDir;
class QString;

// In start.cpp, under LOOM_AI_TEST_PERIODIC in the seven-argument block,
// before constructing InstalledHost:
// if (preparePeriodic(profile, stage))
//     audited = [=](auto& h) { exercisePeriodic(h, packages, profile, args[4], port, stage); };
// Four separate processes share a new temporary directory and one loopback audit proxy.
// Run --periodic-create, --periodic-first, --periodic-second, --periodic-reopen in order.
// The proxy must observe respectively one direct seed, one summary, one summary, no requests.
bool preparePeriodic(const QDir& workspace, const QString& stage);
void exercisePeriodic(InstalledHost& host, const QDir& packages, const QDir& workspace,
                      const QString& model, unsigned short port, const QString& stage);
