#include "session_controller.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

using namespace loom_ai;

template<class Predicate> static void waitFor(Predicate test, const char* why)
{
    QElapsedTimer time;
    time.start();
    while (!test() && time.elapsed() < 90000) {
        QApplication::processEvents();
        QThread::msleep(3);
    }
    if (!test()) throw std::runtime_error(why);
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QTemporaryDir directory;
    try {
        if (!directory.isValid()) throw std::runtime_error("temporary history unavailable");
        const QString endpoint = qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT", "http://127.0.0.1:8000/v1/chat/completions");
        const QString model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL", "qwen35-4b");
        {
            QSettings prefs(directory.filePath("models.ini"), QSettings::IniFormat);
            prefs.setValue("provider", "vllm"); prefs.setValue("model", model); prefs.setValue("endpoint", endpoint);
        }
        SessionController controller(directory.path());
        controller.bindTo({});
        auto widget = controller.createPage();
        auto* view = static_cast<loom::ai::ui::WorkbenchView*>(widget.get());
        auto* prompt = view->findChild<QPlainTextEdit*>("loomAiPrompt");
        auto* send = view->findChild<QPushButton*>("loomAiSend");
        auto* stop = view->findChild<QPushButton*>("loomAiStop");
        if (!prompt || !send || !stop) throw std::runtime_error("missing UI controls");
        const QString marker = "ORANGE-741";
        prompt->setPlainText("请只回复下面的校验词：" + marker);
        waitFor([&] { return send->isEnabled(); }, "session unavailable");
        send->click();
        waitFor([&] { return prompt->toPlainText().isEmpty(); }, "send was not accepted");
        waitFor([&] { return stop->isHidden(); }, "model answer timed out");
        prompt->setPlainText("上条消息里要求你回复的校验词是什么？只回复那个校验词。");
        waitFor([&] { return send->isEnabled(); }, "second turn unavailable");
        send->click();
        waitFor([&] { return prompt->toPlainText().isEmpty(); }, "second turn was not accepted");
        waitFor([&] { return stop->isHidden(); }, "follow-up answer timed out");
        prompt->setPlainText("请逐行写出从一到两百的数字。");
        waitFor([&] { return send->isEnabled(); }, "stop test unavailable");
        send->click();
        waitFor([&] { return prompt->toPlainText().isEmpty(); }, "stop test not accepted");
        stop->click();
        waitFor([&] { return stop->isHidden(); }, "stop was not settled");
        auto drained = controller.stop();
        waitFor([&] { return drained.isReady(); }, "plugin did not drain");
        if (!drained.tryResult()->hasValue()) throw std::runtime_error("retirement failure");

        HistoryStore reopened(directory.path());
        const auto sessions = reopened.conversations();
        if (sessions.size() != 1) throw std::runtime_error("unexpected history");
        const auto turns = reopened.turns(sessions.first().id);
        if (turns.size() != 3 || turns[0].status != "completed" || turns[1].status != "completed" ||
            !turns[0].text.contains(marker, Qt::CaseInsensitive) || !turns[1].text.contains(marker, Qt::CaseInsensitive) ||
            turns[2].status != "cancelled")
            throw std::runtime_error("real-model history or cancellation did not match");
        std::cout << QJsonDocument(QJsonObject{{"model",model},{"endpoint",endpoint},{"completed",2},
            {"markerRoundTrip",true},{"cancelled",1},{"reopened",true}}).toJson(QJsonDocument::Compact).constData() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
