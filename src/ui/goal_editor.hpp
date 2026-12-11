#pragma once

#include <QString>

namespace loom::ai::ui {

enum class GoalAction { SaveAndRun, Resume, Pause, Clear };

struct GoalPanelState {
    QString goalId, objective, status, model, endpoint, workspaceId;
    quint64 revision = 0;
    int admittedRounds = 0, roundLimit = 8;
    bool visible = false, canOpen = false;
    bool maySave = false, mayResume = false, mayPause = false, mayClear = false;
    bool modelControl = false;
    QString workspaceSearchGeneration;
};

}
