#pragma once

class InstalledHost;
class QDialog;
class QString;

QDialog* openInstalledReminders(InstalledHost& host);
void exerciseInstalledReminders(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
void exerciseInstalledReminderManagement(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
void exerciseInstalledCalendar(InstalledHost& host, const QString& trial, const QString& evidence, const QString& phase);
