#include "history_location.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void run()
{
    QTemporaryDir appData;
    QTemporaryDir customHistory;
    check(appData.isValid() && customHistory.isValid(), "Temporary test directory failed");
    const auto base = appData.path();
    const auto stock = QDir(base).filePath("platform-workspace");
    check(QDir().mkpath(stock), "Could not set up platform workspace");

    const auto standard = defaultHistoryLocation(base, {"workbench"});
    const auto restarted = defaultHistoryLocation(base, {"workbench", "--workspace", stock});
    const auto retry = defaultHistoryLocation(base, {"workbench", "--safe-desktop", "--workspace=" + stock});
    check(!standard.choiceFile.isEmpty() && standard.directory == restarted.directory &&
          standard.directory == retry.directory, "Restart changed the default task history");

    const auto developer = defaultHistoryLocation(base, {"workbench", "-m", "test.json"});
    const auto named = defaultHistoryLocation(base, {"workbench", "-w", QDir(base).filePath("other")});
    check(developer.directory != standard.directory && named.directory != standard.directory &&
          QDir::isAbsolutePath(named.directory), "Independent launch workspaces shared history");
    check(saveHistoryLocation(standard.choiceFile, customHistory.path()), "Could not store an explicit history choice");
    check(defaultHistoryLocation(base, {"workbench"}).directory == customHistory.path() &&
          defaultHistoryLocation(base, {"workbench", "--workspace", stock}).directory == customHistory.path() &&
          defaultHistoryLocation(base, {"workbench", "-w", QDir(base).filePath("other")}).directory == named.directory,
          "History choice did not survive restart or crossed workspace boundaries");
    check(!saveHistoryLocation(standard.choiceFile, "relative") &&
          defaultHistoryLocation({}, {"workbench"}).directory.isEmpty(),
          "Accepted a data location outside a known absolute directory");
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try { run(); return 0; }
    catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
