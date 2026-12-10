#pragma once
#include "history_lane.hpp"
#include "summary_job.hpp"
#include "workbench_view.hpp"
#include <QPointer>

namespace loom_ai {
class SummaryController final : public QObject {
public:
    using View = loom::ai::ui::WorkbenchView;
    using Settings = loom::ai::ui::ModelSettings;
    SummaryController(HistoryLane& lane, std::function<void(const QString&)> beginWrite, std::function<void(const QString&)> reload,
                      std::function<void(const QString&)> error);
    void bind(View* page);
    void setHistory(QString conversation, const QVector<HistoryTurn>& history, std::optional<HistorySummary> stored);
    void setRoute(const Settings& settings, bool ready);
    QVector<ModelMessage> messagesForRun() const;
    const std::optional<HistorySummary>& storedSummary() const { return stored_; }
    bool usesStoredSummary() const;
    void poll();
    void closeDialog();
    bool busy() const { return job_.busy(); }

private:
    void refresh();
    void open(const QString& conversation);
    void generate(const QString& dialog, const QString& lastRun);
    void apply(const QString& dialog);
    void restore(const QString& conversation);
    int coveredCount() const;
    HistoryLane& lane_;
    std::function<void(const QString&)> beginWrite_, reload_, error_;
    QPointer<View> page_;
    Settings settings_;
    QString conversation_;
    QVector<ContextSummaryTurn> turns_;
    std::optional<HistorySummary> stored_;
    int storedPrefix_ = 0;
    bool ready_ = false;
    QString dialog_, jobDialog_;
    QVector<ContextSummaryTurn> shown_;
    ContextSummaryRequest approved_;
    QString preview_;
    SummaryJob job_;
};
}
