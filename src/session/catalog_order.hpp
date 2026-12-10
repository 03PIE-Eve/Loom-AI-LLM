#pragma once

#include "history_store.hpp"
#include <QByteArray>
#include <QHash>
#include <QStringList>

namespace loom_ai {

// Manual sequences include all registered sessions, including those hidden by the current filters.
class SessionCatalogOrder final {
public:
    static SessionCatalogOrder fromSettings(const QByteArray& value);
    QByteArray settings() const;
    bool manual() const noexcept { return manual_; }
    QString mode() const;
    void startManual(const QVector<HistoryConversation>& catalog);
    bool reconcile(const QVector<HistoryConversation>& catalog);
    QVector<HistoryConversation> visibleOrder(const QVector<HistoryConversation>& visible, bool flat) const;
    bool move(const QVector<HistoryConversation>& visible, bool flat,
              const QString& source, const QString& target, bool before);
    bool promotePinned(const QString& id);

private:
    bool manual_ = false;
    QStringList flat_;
    QHash<QString, QStringList> groups_;
};

}
