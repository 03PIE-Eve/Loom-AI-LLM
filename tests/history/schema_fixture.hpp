#pragma once

// Remove v7 additions before fabricating an older database from a current test store.
#define LOOM_TEST_REMOVE_WORKSPACES_SQL \
    "DROP INDEX workspace_conversations; DROP INDEX task_runs;" \
    "ALTER TABLE conversations DROP COLUMN workspace;" \
    "ALTER TABLE first_submissions DROP COLUMN initial_workspace; DROP TABLE workspaces;"
