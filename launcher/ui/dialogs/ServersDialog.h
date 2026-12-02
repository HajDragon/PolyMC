// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PolyMC - Minecraft Launcher
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <QDialog>
#include <QPair>

class QCheckBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class ServerManager;
class Task;

/** Lists dedicated servers and lets the user create, start and stop them. */
class ServersDialog : public QDialog
{
    Q_OBJECT
public:
    ServersDialog(ServerManager* manager, QWidget* parent = nullptr);

private:
    QString selected() const;
    void refresh();
    void updateButtons();
    void showLog();
    void createServer();
    void startServer();
    void editProperties();
    /** Sets up playit.gg as needed; returns the public address or empty. */
    QString shareOnline(const QString& name, QString* error);
    /** Links PolyMC to playit.gg, again replaces the current link. */
    bool linkPlayit(QString* error, bool again);
    /** Runs a task in a progress dialog, takes ownership of it. */
    bool runTask(Task* task, QString* error);
    bool loadVersions();

    ServerManager* m_manager;
    QListWidget* m_list;
    QPlainTextEdit* m_console;
    QLineEdit* m_command;
    QPushButton* m_start;
    QPushButton* m_stop;
    QPushButton* m_folder;
    QGroupBox* m_options;
    QCheckBox* m_share;
    QLabel* m_address;
    QPushButton* m_copy;
    QPushButton* m_relink;
    /** Release id and version JSON url, newest first. */
    QList<QPair<QString, QString>> m_versions;
};
