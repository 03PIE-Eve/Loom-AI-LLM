#pragma once
#include <QString>
#include <functional>
#include <optional>

class QWidget;
class QObject;
namespace loom::ai::ui {
enum class SendScope { ConversationHistory, Retry, WorkspaceSearch };
void askSendScope(QWidget* page, QObject* receiver, SendScope scope, const QString& question,
                  std::function<void(std::optional<bool>)> decision);
}
