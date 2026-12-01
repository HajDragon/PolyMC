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

#include "ServerManager.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include "Application.h"
#include "FileSystem.h"
#include "net/ChecksumValidator.h"
#include "net/Download.h"
#include "settings/SettingsObject.h"

static const QString METADATA_FILE = "polymc-server.json";

ServerManager::ServerManager(QObject* parent) : QObject(parent)
{
}

ServerManager::~ServerManager()
{
    // Give running servers the chance to save their worlds before we exit.
    // Tell every server first so they all save at the same time.
    for (auto process : std::as_const(m_processes))
    {
        process->disconnect(this);
        process->write("stop\n");
    }
    for (auto process : std::as_const(m_processes))
    {
        if (!process->waitForFinished(30000))
        {
            process->kill();
            process->waitForFinished(5000);
        }
    }
}

bool ServerManager::isValidName(const QString& name)
{
    // The name becomes a folder name, so keep it to characters that are safe
    // on every OS and can't escape the servers folder.
    static const QRegularExpression valid(
        "^[A-Za-z0-9_-]([A-Za-z0-9 _.-]{0,38}[A-Za-z0-9_-])?$");
    return valid.match(name).hasMatch();
}

QString ServerManager::rootDir() const
{
    return QDir("servers").absolutePath();
}

QString ServerManager::serverDir(const QString& name) const
{
    return FS::PathCombine(rootDir(), name);
}

QStringList ServerManager::servers() const
{
    QStringList result;
    QDir root(rootDir());
    for (auto& name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot,
                                     QDir::Name | QDir::IgnoreCase))
    {
        if (QFile::exists(FS::PathCombine(root.filePath(name), "server.jar")))
            result << name;
    }
    return result;
}

bool ServerManager::isRunning(const QString& name) const
{
    return m_processes.contains(name);
}

QString ServerManager::log(const QString& name) const
{
    return m_logs.value(name);
}

void ServerManager::append(const QString& name, const QString& text)
{
    // Keep only the most recent output so long-running servers don't grow
    // memory without bound; the full log is in the server's logs/ folder.
    static const qsizetype MAX_LOG = 1024 * 1024;
    auto& log = m_logs[name];
    log += text;
    if (log.size() > MAX_LOG)
        log.remove(0, log.size() - MAX_LOG);
    emit logAppended(name, text);
}

QString ServerManager::start(const QString& name)
{
    if (isRunning(name))
        return {};
    auto dir = serverDir(name);
    if (!QFile::exists(FS::PathCombine(dir, "server.jar")))
        return tr("Server '%1' has no server.jar.").arg(name);

    int javaMajor = 8;
    QFile metadata(FS::PathCombine(dir, METADATA_FILE));
    if (metadata.open(QIODevice::ReadOnly))
        javaMajor = QJsonDocument::fromJson(metadata.readAll())
                        .object()
                        .value("javaMajor")
                        .toInt(8);

    auto java = javaForMajor(javaMajor);
    auto process = new QProcess(this);
    process->setWorkingDirectory(dir);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyRead, this,
            [this, name, process]
            { append(name, QString::fromLocal8Bit(process->readAll())); });
    connect(process, &QProcess::finished, this,
            [this, name, process](int code, QProcess::ExitStatus)
            {
                append(name, tr("\n[PolyMC] Server stopped (exit code %1).\n")
                                 .arg(code));
                m_processes.remove(name);
                process->deleteLater();
                emit stateChanged(name);
            });
    connect(process, &QProcess::errorOccurred, this,
            [this, name, process](QProcess::ProcessError error)
            {
                if (error != QProcess::FailedToStart)
                    return;
                append(name, tr("\n[PolyMC] Could not start Java: %1\n")
                                 .arg(process->errorString()));
                m_processes.remove(name);
                process->deleteLater();
                emit stateChanged(name);
            });

    m_processes.insert(name, process);
    append(name, tr("[PolyMC] Starting %1 with %2\n").arg(name, java));
    // shortcut: fixed 2 GB heap and default port 25565, add per-server
    // settings when users need more than one server running at once.
    process->start(java, {"-Xmx2G", "-jar", "server.jar", "nogui"});
    emit stateChanged(name);
    return {};
}

void ServerManager::stop(const QString& name)
{
    sendCommand(name, "stop");
}

void ServerManager::sendCommand(const QString& name, const QString& command)
{
    if (auto process = m_processes.value(name))
    {
        append(name, "> " + command + "\n");
        process->write((command + "\n").toUtf8());
    }
}

ServerDownload parseServerDownload(const QByteArray& versionJson)
{
    auto root = QJsonDocument::fromJson(versionJson).object();
    ServerDownload result;
    result.jarUrl = root.value("downloads")
                        .toObject()
                        .value("server")
                        .toObject()
                        .value("url")
                        .toString();
    result.sha1 = root.value("downloads")
                      .toObject()
                      .value("server")
                      .toObject()
                      .value("sha1")
                      .toString();
    result.javaMajor =
        root.value("javaVersion").toObject().value("majorVersion").toInt(8);
    return result;
}

static JavaRuntime::Provider preferredProvider()
{
    return JavaRuntime::providerFromId(
               APPLICATION->settings()->get("AutomaticJavaProvider").toString())
        .value_or(JavaRuntime::Provider::Mojang);
}

QString javaForMajor(int major)
{
    auto settings = APPLICATION->settings();
    if (settings->get("AutomaticJava").toBool())
    {
        if (auto runtime = JavaRuntime::findInstalled({major}, preferredProvider()))
            return runtime->javaPath;
    }
    auto configured = settings->get("JavaPath").toString();
    return configured.isEmpty() ? "java" : configured;
}

CreateServerTask::CreateServerTask(QString dir, QString versionId,
                                   QString versionJsonUrl)
    : m_dir(std::move(dir)),
      m_versionId(std::move(versionId)),
      m_versionJsonUrl(std::move(versionJsonUrl))
{
}

void CreateServerTask::executeTask()
{
    if (QFileInfo::exists(m_dir))
    {
        emitFailed(tr("A server with this name already exists."));
        return;
    }
    setStatus(tr("Fetching Minecraft %1 server info...").arg(m_versionId));
    auto job = NetJob::Ptr(
        new NetJob("Server version info", APPLICATION->network()));
    job->addNetAction(
        Net::Download::makeByteArray(QUrl(m_versionJsonUrl), m_data.get()));
    runJob(job, &CreateServerTask::versionFetched);
}

void CreateServerTask::runJob(NetJob::Ptr job, void (CreateServerTask::*next)())
{
    m_job = job;
    connect(job.get(), &Task::progress, this, &Task::setProgress);
    connect(job.get(), &Task::succeeded, this, next);
    connect(job.get(), &Task::failed, this, &CreateServerTask::fail);
    job->start();
}

void CreateServerTask::versionFetched()
{
    m_download = parseServerDownload(*m_data);
    if (m_download.jarUrl.isEmpty())
    {
        fail(tr("Minecraft %1 has no official server download.")
                 .arg(m_versionId));
        return;
    }
    if (!FS::ensureFolderPathExists(m_dir))
    {
        fail(tr("Could not create the folder %1").arg(m_dir));
        return;
    }
    setStatus(tr("Downloading Minecraft %1 server...").arg(m_versionId));
    auto job = NetJob::Ptr(new NetJob("Server jar", APPLICATION->network()));
    auto download = Net::Download::makeFile(
        QUrl(m_download.jarUrl), FS::PathCombine(m_dir, "server.jar"));
    if (!m_download.sha1.isEmpty())
        download->addValidator(new Net::ChecksumValidator(
            QCryptographicHash::Sha1, QByteArray::fromHex(m_download.sha1.toLatin1())));
    job->addNetAction(download);
    runJob(job, &CreateServerTask::jarDownloaded);
}

void CreateServerTask::jarDownloaded()
{
    try
    {
        FS::write(FS::PathCombine(m_dir, "eula.txt"), "eula=true\n");
        QJsonObject metadata{{"version", m_versionId},
                             {"javaMajor", m_download.javaMajor}};
        FS::write(FS::PathCombine(m_dir, METADATA_FILE),
                  QJsonDocument(metadata).toJson());
    }
    catch (const Exception& e)
    {
        fail(e.cause());
        return;
    }

    auto settings = APPLICATION->settings();
    if (!settings->get("AutomaticJava").toBool() ||
        JavaRuntime::findInstalled({m_download.javaMajor}, preferredProvider()))
    {
        emitSucceeded();
        return;
    }

    setStatus(tr("Installing Java %1...").arg(m_download.javaMajor));
    m_javaTask.reset(new JavaRuntime::InstallTask(preferredProvider(),
                                                  {m_download.javaMajor}));
    connect(m_javaTask.get(), &Task::progress, this, &Task::setProgress);
    connect(m_javaTask.get(), &Task::finished, this,
            [this]
            {
                // The server itself is ready; starting falls back to the Java
                // from the settings if this install failed.
                if (!m_javaTask->wasSuccessful())
                    logWarning(tr("Could not install Java %1: %2")
                                   .arg(m_download.javaMajor)
                                   .arg(m_javaTask->failReason()));
                emitSucceeded();
            });
    m_javaTask->start();
}

void CreateServerTask::fail(const QString& reason)
{
    FS::deletePath(m_dir);
    emitFailed(reason);
}
