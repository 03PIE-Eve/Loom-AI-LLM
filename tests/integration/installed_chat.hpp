#pragma once

#include "installed_host.hpp"

#include <QWidget>

class QPushButton;

template<class T>
T* control(const InstalledHost& host, const char* name)
{
    auto* page = host.chat();
    verify(page != nullptr, "expected installed conversation UI to remain open");
    auto* widget = page->findChild<T*>(QString::fromLatin1(name));
    verify(widget != nullptr, name);
    return widget;
}

int answersWith(const InstalledHost& host, const QString& text, Qt::CaseSensitivity match = Qt::CaseSensitive);
QPushButton* reportForAnswer(const InstalledHost& host, const QString& text);
void submit(InstalledHost& host, const QString& text, bool enhanced = false);
void chooseMaterial(InstalledHost& host, const QString& path);
