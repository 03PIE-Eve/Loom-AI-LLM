#include "history_store.hpp"
#include "schema_fixture.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <sqlite3.h>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace loom_ai;

void check(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

template<class F> void rejected(F&& run)
{
    try { run(); }
    catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Unexpectedly accepted reminder delivery");
}

void exercise()
{
    QTemporaryDir temp;
    QTemporaryDir another;
    QTemporaryDir copy;
    check(temp.isValid() && another.isValid() && copy.isValid(), "cannot create isolated history");
    QString conversation, otherConversation;
    {
        HistoryStore current(temp.path());
        conversation = current.createConversation("meeting");
        otherConversation = current.createConversation("separate");
    }
    sqlite3* db = nullptr;
    const auto path = temp.filePath("history.sqlite3").toUtf8();
    check(sqlite3_open_v2(path.constData(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK, "cannot open v8 fixture");
    const auto rc = sqlite3_exec(db, "BEGIN;" LOOM_TEST_REMOVE_REMINDERS_SQL "PRAGMA user_version=8; COMMIT;",
                                nullptr, nullptr, nullptr);
    sqlite3_close(db);
    check(rc == SQLITE_OK, "cannot reconstruct v8 fixture");
    const HistoryReminder occurrence{"schedule-1", conversation, QStringLiteral("审阅会议纪要"), "local note", 1796798400000LL};
    QString scope;
    {
        HistoryStore upgraded(temp.path());
        scope = upgraded.reminderScope();
        check(scope.size() == 64 && upgraded.conversation(conversation).has_value(), "upgrade lost history");
        check(upgraded.recordReminder(scope, occurrence), "first occurrence was not recorded");
        auto conflict = occurrence;
        conflict.prompt = "changed note";
        rejected([&] { upgraded.recordReminder(scope, conflict); });
        conflict.id = "outside";
        conflict.conversationId = "unknown";
        rejected([&] { upgraded.recordReminder(scope, conflict); });
        rejected([&] { upgraded.recordReminder(QString(64, '0'), occurrence); });
        check(upgraded.reminderInbox(otherConversation).isEmpty() && upgraded.turns(conversation).isEmpty(),
              "reminder entered an unrelated conversation or the model runs");
    }
    {
        HistoryStore reopened(temp.path());
        check(reopened.reminderScope() == scope && !reopened.recordReminder(scope, occurrence),
              "persisted occurrence was duplicated after reopen");
        auto next = occurrence;
        next.dueAtUtcMs += 60000;
        check(reopened.recordReminder(scope, next), "new interval was incorrectly deduplicated");
        auto items = reopened.reminderInbox(conversation);
        check(items.size() == 2 && items.front().dueAtUtcMs == next.dueAtUtcMs &&
              items.back().prompt == occurrence.prompt && items.back().title == occurrence.title,
              "committed reminders were changed or sorted incorrectly");
    }
    HistoryStore independent(another.path());
    check(independent.reminderScope() != scope && independent.reminderInbox().isEmpty(), "unrelated history inherited the reminder scope");
    check(QFile::copy(temp.filePath("history.sqlite3"), copy.filePath("history.sqlite3")), "cannot copy the closed history");
    HistoryStore copied(copy.path());
    check(copied.reminderScope() != scope && copied.reminderInbox(conversation).size() == 2,
          "copy did not preserve past deliveries with an independent scope");
    rejected([&] { copied.recordReminder(scope, occurrence); });
}
}

int main()
{
    try { exercise(); }
    catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
}
