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

#include "ServersBridge.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>

#include "Application.h"
#include "DesktopServices.h"
#include "FileSystem.h"
#include "net/Download.h"
#include "net/NetJob.h"
#include "servers/PlayitManager.h"
#include "servers/ServerManager.h"
#include "ui/dialogs/ProgressDialog.h"

static const QString VERSION_MANIFEST =
    "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";

ServersBridge::ServersBridge(ServerManager* manager, QWidget* dialogParent)
    : QObject(dialogParent), m_manager(manager), m_parent(dialogParent)
{
    connect(m_manager, &ServerManager::stateChanged, this,
            &ServersBridge::listChanged);
    connect(m_manager, &ServerManager::logAppended, this,
            &ServersBridge::logAppended);
}

QVariantList ServersBridge::list() const
{
    QVariantList result;
    for (auto& name : m_manager->servers())
    {
        int maxPlayers = m_manager->property(name, "max-players", "20").toInt();
        auto started = m_manager->startedAt(name);
        result << QVariantMap{
            {"name", name},
            {"version", m_manager->version(name)},
            {"port", m_manager->port(name)},
            {"running", m_manager->isRunning(name)},
            {"shared", m_manager->sharesOnline(name)},
            {"address", m_manager->publicAddress(name)},
            {"players", m_manager->players(name)},
            {"maxPlayers", maxPlayers},
            {"startedAt", started.isValid() ? started.toMSecsSinceEpoch() : 0},
        };
    }
    return result;
}

QString ServersBridge::pixelFont() const
{
    // Minecrafter is free for personal use only, so it is not shipped: the
    // user drops it in <data dir>/fonts and the UI picks it up.
    QDir fonts("fonts");
    for (auto& file : fonts.entryList({"*.ttf", "*.otf"}, QDir::Files))
    {
        if (file.contains("minecrafter", Qt::CaseInsensitive))
            return QUrl::fromLocalFile(fonts.absoluteFilePath(file)).toString();
    }
    return {};
}

QString ServersBridge::log(const QString& name) const
{
    return m_manager->log(name);
}

void ServersBridge::start(const QString& name)
{
    QString address;
    if (m_manager->sharesOnline(name))
    {
        QString error;
        address = shareOnline(name, &error);
        if (address.isEmpty())
        {
            auto answer = QMessageBox::question(
                m_parent, tr("Servers"),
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
        QMessageBox::warning(m_parent, tr("Servers"), error);
        return;
    }
    if (!address.isEmpty())
        m_manager->sharedAt(name, address);
}

void ServersBridge::stop(const QString& name)
{
    m_manager->stop(name);
}

void ServersBridge::command(const QString& name, const QString& command)
{
    m_manager->sendCommand(name, command);
}

void ServersBridge::openFolder(const QString& name)
{
    DesktopServices::openPath(m_manager->serverDir(name));
}

void ServersBridge::copy(const QString& text)
{
    QGuiApplication::clipboard()->setText(text);
}

void ServersBridge::setShared(const QString& name, bool share)
{
    m_manager->setSharesOnline(name, share);
    emit listChanged();
}

void ServersBridge::linkAgain()
{
    QString error;
    if (linkPlayit(&error, true))
        QMessageBox::information(
            m_parent, tr("Share online"),
            tr("Siftium is linked to playit.gg. Start a shared server to get "
               "its public address."));
    else if (!error.isEmpty())
        QMessageBox::warning(m_parent, tr("Share online"), error);
}

QVariantList ServersBridge::properties(const QString& name) const
{
    QVariantList result;
    QFile file(m_manager->propertiesPath(name));
    if (!file.open(QIODevice::ReadOnly))
        return result;
    for (auto& [key, value] : parseProperties(QString::fromUtf8(file.readAll())))
        result << QVariantMap{{"key", key}, {"value", value}};
    return result;
}

bool ServersBridge::saveProperties(const QString& name,
                                   const QVariantList& values)
{
    QFile file(m_manager->propertiesPath(name));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    auto text = QString::fromUtf8(file.readAll());
    file.close();

    QList<QPair<QString, QString>> pairs;
    for (auto& value : values)
    {
        auto map = value.toMap();
        pairs.append({map.value("key").toString(), map.value("value").toString()});
    }
    try
    {
        FS::write(m_manager->propertiesPath(name),
                  updateProperties(text, pairs).toUtf8());
    }
    catch (const Exception& e)
    {
        QMessageBox::warning(m_parent, tr("Server properties"), e.cause());
        return false;
    }
    emit listChanged();
    return true;
}

bool ServersBridge::runTask(Task* raw, QString* error)
{
    std::unique_ptr<Task> task(raw);
    ProgressDialog progress(m_parent);
    progress.execWithTask(task.get());
    if (!task->wasSuccessful())
        *error = task->failReason().isEmpty() ? tr("Cancelled.")
                                              : task->failReason();
    return task->wasSuccessful();
}

bool ServersBridge::linkPlayit(QString* error, bool again)
{
    auto playit = m_manager->playit();
    if (!playit->isInstalled() && !runTask(playit->makeInstallTask(), error))
        return false;
    auto text =
        again ? tr("Your browser will open playit.gg: sign in and approve "
                   "Siftium to link it again. This replaces the current link.")
              : tr("To share servers online, Siftium links to a free playit.gg "
                   "account. Your browser will open playit.gg: sign in or "
                   "create an account and approve PolyMC. This is needed only "
                   "once.");
    auto answer = QMessageBox::information(m_parent, tr("Share online"), text,
                                           QMessageBox::Ok |
                                               QMessageBox::Cancel);
    if (answer != QMessageBox::Ok)
    {
        *error = again ? QString() : tr("No playit.gg account is linked.");
        return false;
    }
    return runTask(playit->makeLinkTask(), error);
}

QString ServersBridge::shareOnline(const QString& name, QString* error)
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
        ProgressDialog progress(m_parent);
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
            m_parent, tr("Share online"),
            tr("playit.gg no longer accepts Siftium's link. Link it again?"));
        if (answer != QMessageBox::Yes || !linkPlayit(error, true))
            return {};
    }
}

bool ServersBridge::loadVersions()
{
    if (!m_versions.isEmpty())
        return true;

    auto data = std::make_shared<QByteArray>();
    auto job = NetJob::Ptr(
        new NetJob("Minecraft version list", APPLICATION->network()));
    job->addNetAction(
        Net::Download::makeByteArray(QUrl(VERSION_MANIFEST), data.get()));
    ProgressDialog progress(m_parent);
    progress.execWithTask(job.get());
    if (!job->wasSuccessful())
    {
        QMessageBox::warning(m_parent, tr("Servers"),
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

bool ServersBridge::removeServer(const QString& name)
{
    auto text = tr("Delete \"%1\"?\n\nThis permanently deletes the server's "
                   "folder, including its world and every player's progress. "
                   "This cannot be undone.")
                    .arg(name);
    if (m_manager->isRunning(name))
        text += tr("\n\nThe server is running and will be stopped first.");

    auto answer = QMessageBox::warning(m_parent, tr("Delete server"), text,
                                       QMessageBox::Yes | QMessageBox::No,
                                       QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return false;

    auto error = m_manager->removeServer(name);
    if (!error.isEmpty())
    {
        QMessageBox::warning(m_parent, tr("Delete server"), error);
        return false;
    }
    emit listChanged();
    return true;
}

QString ServersBridge::createServer()
{
    if (!loadVersions())
        return {};

    QDialog form(m_parent);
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
        return {};

    auto serverName = name->text().trimmed();
    CreateServerTask task(m_manager->serverDir(serverName),
                          version->currentText(),
                          version->currentData().toString());
    ProgressDialog progress(m_parent);
    progress.execWithTask(&task);
    if (!task.wasSuccessful())
    {
        QMessageBox::warning(m_parent, tr("Servers"),
                             tr("Could not create the server: %1")
                                 .arg(task.failReason()));
        return {};
    }

    emit listChanged();
    return serverName;
}
