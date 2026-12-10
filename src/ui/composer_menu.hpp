#pragma once

#include <QListWidget>
#include <QStringList>
#include <functional>
#include <optional>

class QMouseEvent;
class QPlainTextEdit;

namespace loom::ai::ui {

/** A keyboard-navigable completion list. The editor keeps focus and owns the trigger text. */
class ComposerMenu final : public QListWidget {
public:
    struct Choice {
        QString id;
        QString label;
    };
    using Choices = std::function<QVector<Choice>(QChar)>;
    using Activate = std::function<void(const QString&)>;
    using RequestDirectories = std::function<void(quint64, const QString&)>;
    using CancelDirectories = std::function<void()>;
    using ChooseDirectory = std::function<void(int, const QString&, const QString&)>;

    ComposerMenu(QPlainTextEdit* editor, Choices choices, Activate activate,
                 RequestDirectories requestDirectories = {}, CancelDirectories cancelDirectories = {},
                 ChooseDirectory chooseDirectory = {});
    void refreshIfOpen();
    void setDirectoriesAvailable(bool available);
    void setDirectoryCandidates(quint64 epoch, const QStringList& paths);
    void cancelDirectoryLookup();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    struct DirectoryLookup {
        quint64 epoch;
        int start;
        QString parent;
        QStringList paths;
        bool pending = true;
    };

    void refresh();
    void resetDirectoryLookup();
    void accept(QListWidgetItem* item, bool drill = false);

    QPlainTextEdit* editor_;
    Choices choices_;
    Activate activate_;
    RequestDirectories requestDirectories_;
    CancelDirectories cancelDirectories_;
    ChooseDirectory chooseDirectory_;
    std::optional<DirectoryLookup> directoryLookup_;
    quint64 directoryEpoch_ = 0;
    int tokenStart_ = -1;
    bool directoriesAvailable_ = false;
    bool editing_ = false;
    bool mouseDrills_ = false;
};

} // namespace loom::ai::ui
