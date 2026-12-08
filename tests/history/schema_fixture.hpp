#pragma once

#define LOOM_TEST_REMOVE_REMINDERS_SQL "DROP TABLE reminder_inbox; DROP TABLE reminder_identity;"

// Remove the catalog and subsequent additions before constructing an older database.
#define LOOM_TEST_REMOVE_WORKSPACES_SQL \
    LOOM_TEST_REMOVE_REMINDERS_SQL \
    "DROP INDEX workspace_conversations; DROP INDEX task_runs;" \
    "ALTER TABLE conversations DROP COLUMN workspace;" \
    "ALTER TABLE first_submissions DROP COLUMN initial_workspace; DROP TABLE workspaces;"
