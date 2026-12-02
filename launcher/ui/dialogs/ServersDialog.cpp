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
#include <QClipboard>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHeaderView>
#include <QTableWidget>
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
#include "FileSystem.h"
#include "servers/PlayitManager.h"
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

    // Options of the selected server, shown under the list.
    m_options = new QGroupBox(tr("Server options"), this);
    auto properties = new QPushButton(tr("Edit server.&properties..."), m_options);
    m_share = new QCheckBox(tr("Share &online with playit.gg"), m_options);
    m_share->setToolTip(
        tr("Lets friends join from anywhere through a free playit.gg tunnel, "
           "no port forwarding needed."));
    m_address = new QLabel(m_options);
    m_address->setWordWrap(true);
    m_address->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_copy = new QPushButton(tr("&Copy address"), m_options);
    m_relink = new QPushButton(tr("&Link playit.gg again..."), m_options);
    m_relink->setToolTip(tr("Use this if sharing stopped working or to switch "
                            "to another playit.gg account."));
    auto options = new QVBoxLayout(m_options);
    options->addWidget(properties);
    options->addWidget(m_share);
    options->addWidget(m_address);
    options->addWidget(m_copy);
    options->addWidget(m_relink);

    auto leftWidget = new QWidget(this);
    leftWidget->setMaximumWidth(260);
    auto left = new QVBoxLayout(leftWidget);
    left->setContentsMargins(0, 0, 0, 0);
    left->addWidget(m_list);
    left->addWidget(m_options);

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
    // Enter in the command box must only send the command, not press a
    // dialog default button.
    for (auto button :
         {create, m_start, m_stop, m_folder, properties, m_copy, m_relink})
        button->setAutoDefault(false);
    for (auto button : {create, m_start, m_stop, m_folder})
        buttons->addWidget(button);
    buttons->addStretch();

    auto right = new QVBoxLayout;
    right->addLayout(buttons);
    right->addWidget(m_console);
    right->addWidget(m_command);

    auto layout = new QHBoxLayout(this);
    layout->addWidget(leftWidget);
    layout->addLayout(right);

    connect(create, &QPushButton::clicked, this, &ServersDialog::createServer);
    connect(m_start, &QPushButton::clicked, this, &ServersDialog::startServer);
    connect(properties, &QPushButton::clicked, this,
            &ServersDialog::editProperties);
    connect(m_share, &QCheckBox::toggled, this,
            [this](bool share)
            {
                m_manager->setSharesOnline(selected(), share);
                updateButtons();
            });
    connect(m_relink, &QPushButton::clicked, this,
            [this]
            {
                QString error;
                if (linkPlayit(&error, true))
                    QMessageBox::information(
                        this, tr("Share online"),
                        tr("PolyMC is linked to playit.gg. Start a shared "
                           "server to get its public address."));
                else if (!error.isEmpty())
                    QMessageBox::warning(this, tr("Share online"), error);
            });
    connect(m_copy, &QPushButton::clicked, this,
            [this]
            {
                QGuiApplication::clipboard()->setText(
                    m_manager->publicAddress(selected()));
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

    m_options->setVisible(!name.isEmpty());
    if (name.isEmpty())
        return;
    bool share = m_manager->sharesOnline(name);
    {
        QSignalBlocker block(m_share);
        m_share->setChecked(share);
    }
    auto address = m_manager->publicAddress(name);
    m_copy->setVisible(!address.isEmpty());
    m_relink->setVisible(share);
    if (!address.isEmpty())
        m_address->setText(tr("Players can join at:\n%1").arg(address));
    else if (share && running)
        m_address->setText(tr("Restart the server to share it online."));
    else if (share)
        m_address->setText(
            tr("Gets a public address when the server starts."));
    else
        m_address->setText(
            tr("Only players on your network can join (port %1).")
                .arg(m_manager->port(name)));
}

void ServersDialog::startServer()
{
    auto name = selected();
    QString address;
    if (m_manager->sharesOnline(name))
    {
        QString error;
        address = shareOnline(name, &error);
        if (address.isEmpty())
        {
            auto answer = QMessageBox::question(
                this, tr("Servers"),
                tr("Could not share the server online:\n%1\n\n"
                   "Start it for your network only?")
                    .arg(error));
            if (answer != QMessageBox::Yes)
                return;
        }
    }

    auto error = m_manager->start(name);
    if (!error.isEmpty())
    {
        QMessageBox::warning(this, tr("Servers"), error);
        return;
    }
    if (!address.isEmpty())
        m_manager->sharedAt(name, address);
}

bool ServersDialog::runTask(Task* raw, QString* error)
{
    std::unique_ptr<Task> task(raw);
    ProgressDialog progress(this);
    progress.execWithTask(task.get());
    if (!task->wasSuccessful())
        *error = task->failReason().isEmpty() ? tr("Cancelled.")
                                              : task->failReason();
    return task->wasSuccessful();
}

bool ServersDialog::linkPlayit(QString* error, bool again)
{
    auto playit = m_manager->playit();
    if (!playit->isInstalled() && !runTask(playit->makeInstallTask(), error))
        return false;
    auto text =
        again ? tr("Your browser will open playit.gg: sign in and approve "
                   "PolyMC to link it again. This replaces the current link.")
              : tr("To share servers online, PolyMC links to a free playit.gg "
                   "account. Your browser will open playit.gg: sign in or "
                   "create an account and approve PolyMC. This is needed only "
                   "once.");
    auto answer = QMessageBox::information(this, tr("Share online"), text,
                                           QMessageBox::Ok |
                                               QMessageBox::Cancel);
    if (answer != QMessageBox::Ok)
    {
        *error = again ? QString() : tr("No playit.gg account is linked.");
        return false;
    }
    return runTask(playit->makeLinkTask(), error);
}

QString ServersDialog::shareOnline(const QString& name, QString* error)
{
    auto playit = m_manager->playit();
    if (!playit->isInstalled() && !runTask(playit->makeInstallTask(), error))
        return {};
    if (!playit->isLinked() && !linkPlayit(error, false))
        return {};

    for (bool retried = false;; retried = true)
    {
        std::unique_ptr<Task> raw(
            playit->makeTunnelTask(m_manager->port(name)));
        auto tunnel = static_cast<PlayitTunnelTask*>(raw.get());
        ProgressDialog progress(this);
        progress.execWithTask(tunnel);
        if (tunnel->wasSuccessful())
            return tunnel->address();
        *error = tunnel->failReason();

        // playit.gg revokes keys, e.g. when the agent is removed online.
        bool rejected = error->contains("InvalidAgentKey") ||
                        error->contains("\"auth\"");
        if (retried || !rejected)
            return {};
        auto answer = QMessageBox::question(
            this, tr("Share online"),
            tr("playit.gg no longer accepts PolyMC's link. Link it again?"));
        if (answer != QMessageBox::Yes || !linkPlayit(error, true))
            return {};
    }
}

void ServersDialog::editProperties()
{
    auto name = selected();
    QFile file(m_manager->propertiesPath(name));
    if (!file.exists())
    {
        QMessageBox::information(
            this, tr("Server properties"),
            tr("server.properties is created the first time the server "
               "starts. Start '%1' once, then edit its options here.")
                .arg(name));
        return;
    }
    if (!file.open(QIODevice::ReadOnly))
    {
        QMessageBox::warning(this, tr("Server properties"),
                             file.errorString());
        return;
    }
    auto text = QString::fromUtf8(file.readAll());
    file.close();
    auto properties = parseProperties(text);

    QDialog editor(this);
    editor.setWindowTitle(tr("%1 - server.properties").arg(name));
    editor.resize(560, 600);
    auto filter = new QLineEdit(&editor);
    filter->setPlaceholderText(tr("Search..."));
    auto table = new QTableWidget(properties.size(), 2, &editor);
    table->setHorizontalHeaderLabels({tr("Property"), tr("Value")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->hide();
    for (int row = 0; row < properties.size(); ++row)
    {
        auto key = new QTableWidgetItem(properties[row].first);
        key->setFlags(key->flags() & ~Qt::ItemIsEditable);
        table->setItem(row, 0, key);
        table->setItem(row, 1, new QTableWidgetItem(properties[row].second));
    }
    auto hint = new QLabel(m_manager->isRunning(name)
                               ? tr("Changes apply after the server restarts.")
                               : QString(),
                           &editor);
    auto box = new QDialogButtonBox(
        QDialogButtonBox::Save | QDialogButtonBox::Cancel, &editor);
    auto layout = new QVBoxLayout(&editor);
    layout->addWidget(filter);
    layout->addWidget(table);
    layout->addWidget(hint);
    layout->addWidget(box);
    connect(filter, &QLineEdit::textChanged, &editor,
            [table](const QString& text)
            {
                for (int row = 0; row < table->rowCount(); ++row)
                    table->setRowHidden(
                        row, !table->item(row, 0)->text().contains(
                                 text, Qt::CaseInsensitive));
            });
    connect(box, &QDialogButtonBox::accepted, &editor,
            [&editor]
            {
                // Enter in a cell saves before the cell commits; losing focus
                // makes the open cell editor commit its value first.
                if (auto focused = editor.focusWidget())
                    focused->clearFocus();
                editor.accept();
            });
    connect(box, &QDialogButtonBox::rejected, &editor, &QDialog::reject);
    if (editor.exec() != QDialog::Accepted)
        return;

    QList<QPair<QString, QString>> values;
    for (int row = 0; row < table->rowCount(); ++row)
        values.append({table->item(row, 0)->text(), table->item(row, 1)->text()});
    try
    {
        FS::write(m_manager->propertiesPath(name),
                  updateProperties(text, values).toUtf8());
    }
    catch (const Exception& e)
    {
        QMessageBox::warning(this, tr("Server properties"), e.cause());
    }
    updateButtons();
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
