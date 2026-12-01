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

#include "ServersDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QVBoxLayout>

#include "Application.h"
#include "DesktopServices.h"
#include "net/Download.h"
#include "net/NetJob.h"
#include "servers/ServerManager.h"
#include "ui/dialogs/ProgressDialog.h"

static const QString VERSION_MANIFEST =
    "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";

ServersDialog::ServersDialog(ServerManager* manager, QWidget* parent)
    : QDialog(parent), m_manager(manager)
{
    setWindowTitle(tr("Servers"));
    resize(900, 550);

    m_list = new QListWidget(this);
    m_list->setMaximumWidth(260);

    auto create = new QPushButton(tr("&New server..."), this);
    m_start = new QPushButton(tr("&Start"), this);
    m_stop = new QPushButton(tr("S&top"), this);
    m_folder = new QPushButton(tr("Open &folder"), this);

    m_console = new QPlainTextEdit(this);
    m_console->setReadOnly(true);
    m_console->setMaximumBlockCount(5000);
    m_console->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_command = new QLineEdit(this);
    m_command->setPlaceholderText(tr("Server command, e.g. op <player>"));

    auto buttons = new QHBoxLayout;
    for (auto button : {create, m_start, m_stop, m_folder})
    {
        // Enter in the command box must only send the command, not press a
        // dialog default button.
        button->setAutoDefault(false);
        buttons->addWidget(button);
    }
    buttons->addStretch();

    auto right = new QVBoxLayout;
    right->addLayout(buttons);
    right->addWidget(m_console);
    right->addWidget(m_command);

    auto layout = new QHBoxLayout(this);
    layout->addWidget(m_list);
    layout->addLayout(right);

    connect(create, &QPushButton::clicked, this, &ServersDialog::createServer);
    connect(m_start, &QPushButton::clicked, this,
            [this]
            {
                auto error = m_manager->start(selected());
                if (!error.isEmpty())
                    QMessageBox::warning(this, tr("Servers"), error);
            });
    connect(m_stop, &QPushButton::clicked, this,
            [this] { m_manager->stop(selected()); });
    connect(m_folder, &QPushButton::clicked, this,
            [this]
            { DesktopServices::openPath(m_manager->serverDir(selected())); });
    connect(m_command, &QLineEdit::returnPressed, this,
            [this]
            {
                m_manager->sendCommand(selected(), m_command->text());
                m_command->clear();
            });
    connect(m_list, &QListWidget::currentRowChanged, this,
            [this]
            {
                showLog();
                updateButtons();
            });
    connect(m_manager, &ServerManager::stateChanged, this,
            &ServersDialog::refresh);
    connect(m_manager, &ServerManager::logAppended, this,
            [this](const QString& name, const QString& text)
            {
                if (name != selected())
                    return;
                m_console->moveCursor(QTextCursor::End);
                m_console->insertPlainText(text);
                m_console->verticalScrollBar()->setValue(
                    m_console->verticalScrollBar()->maximum());
            });

    refresh();
}

QString ServersDialog::selected() const
{
    auto item = m_list->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void ServersDialog::refresh()
{
    auto current = selected();
    m_list->clear();
    for (auto& name : m_manager->servers())
    {
        auto item = new QListWidgetItem(
            m_manager->isRunning(name) ? tr("%1 (running)").arg(name) : name,
            m_list);
        item->setData(Qt::UserRole, name);
        if (name == current)
            m_list->setCurrentItem(item);
    }
    if (!m_list->currentItem() && m_list->count())
        m_list->setCurrentRow(0);
    updateButtons();
}

void ServersDialog::updateButtons()
{
    auto name = selected();
    bool running = !name.isEmpty() && m_manager->isRunning(name);
    m_start->setEnabled(!name.isEmpty() && !running);
    m_stop->setEnabled(running);
    m_command->setEnabled(running);
    m_folder->setEnabled(!name.isEmpty());
}

void ServersDialog::showLog()
{
    m_console->setPlainText(m_manager->log(selected()));
    m_console->verticalScrollBar()->setValue(
        m_console->verticalScrollBar()->maximum());
}

bool ServersDialog::loadVersions()
{
    if (!m_versions.isEmpty())
        return true;

    auto data = std::make_shared<QByteArray>();
    auto job = NetJob::Ptr(
        new NetJob("Minecraft version list", APPLICATION->network()));
    job->addNetAction(
        Net::Download::makeByteArray(QUrl(VERSION_MANIFEST), data.get()));
    ProgressDialog progress(this);
    progress.execWithTask(job.get());
    if (!job->wasSuccessful())
    {
        QMessageBox::warning(this, tr("Servers"),
                             tr("Could not load the Minecraft version list: %1")
                                 .arg(job->failReason()));
        return false;
    }

    auto versions =
        QJsonDocument::fromJson(*data).object().value("versions").toArray();
    for (const auto& value : versions)
    {
        auto version = value.toObject();
        if (version.value("type").toString() == "release")
            m_versions.append({version.value("id").toString(),
                               version.value("url").toString()});
    }
    return !m_versions.isEmpty();
}

void ServersDialog::createServer()
{
    if (!loadVersions())
        return;

    QDialog form(this);
    form.setWindowTitle(tr("New server"));
    auto name = new QLineEdit(&form);
    name->setPlaceholderText(tr("My Server"));
    auto version = new QComboBox(&form);
    for (auto& v : m_versions)
        version->addItem(v.first, v.second);
    auto eula = new QCheckBox(tr("I agree to the Minecraft EULA"), &form);
    auto eulaLink = new QLabel(
        "<a href=\"https://www.minecraft.net/eula\">minecraft.net/eula</a>",
        &form);
    eulaLink->setOpenExternalLinks(true);
    auto box = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &form);
    auto layout = new QFormLayout(&form);
    layout->addRow(tr("Name:"), name);
    layout->addRow(tr("Version (vanilla):"), version);
    layout->addRow(eula, eulaLink);
    layout->addRow(box);

    auto validate = [&]
    {
        auto text = name->text().trimmed();
        bool ok = ServerManager::isValidName(text) &&
                  !m_manager->servers().contains(text, Qt::CaseInsensitive) &&
                  eula->isChecked();
        box->button(QDialogButtonBox::Ok)->setEnabled(ok);
    };
    connect(name, &QLineEdit::textChanged, &form, validate);
    connect(eula, &QCheckBox::toggled, &form, validate);
    connect(box, &QDialogButtonBox::accepted, &form, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &form, &QDialog::reject);
    validate();
    if (form.exec() != QDialog::Accepted)
        return;

    auto serverName = name->text().trimmed();
    CreateServerTask task(m_manager->serverDir(serverName),
                          version->currentText(),
                          version->currentData().toString());
    ProgressDialog progress(this);
    progress.execWithTask(&task);
    if (!task.wasSuccessful())
    {
        QMessageBox::warning(this, tr("Servers"),
                             tr("Could not create the server: %1")
                                 .arg(task.failReason()));
        return;
    }

    refresh();
    auto matches = m_list->findItems(serverName, Qt::MatchExactly);
    if (!matches.isEmpty())
        m_list->setCurrentItem(matches.first());
}
