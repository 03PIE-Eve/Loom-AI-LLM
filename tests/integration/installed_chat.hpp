#pragma once

#include "installed_host.hpp"

#include <QWidget>

class QPushButton;

template<class T>
T* control(const InstalledHost& host, const char* name)
{
    auto* page = host.chat();
    verify(page != nullptr, "expected installed conversation UI to remain open");
    const auto widgets = page->findChildren<T*>(QString::fromLatin1(name));
    verify(!widgets.isEmpty(), name);
    // The Files contribution keeps a hidden legacy panel with the same control names.
    for (auto* widget : widgets)
        if (widget->isVisible()) return widget;
    return widgets.front();
}

int answersWith(const InstalledHost& host, const QString& text, Qt::CaseSensitivity match = Qt::CaseSensitive);
QPushButton* reportForAnswer(const InstalledHost& host, const QString& text);
void submit(InstalledHost& host, const QString& text, bool enhanced = false);
void chooseMaterial(InstalledHost& host, const QString& path);
