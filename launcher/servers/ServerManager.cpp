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
#include "servers/PlayitManager.h"
#include "settings/SettingsObject.h"

static const QString METADATA_FILE = "polymc-server.json";

ServerManager::ServerManager(QObject* parent)
    : QObject(parent), m_playit(new PlayitManager(this))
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

    // Count players from whole lines; output can arrive mid-line.
    auto& partial = m_partialLines[name];
    partial += text;
    auto lines = partial.split('\n');
    partial = lines.takeLast();
    int before = m_players.value(name);
    for (auto& line : lines)
        m_players[name] = qMax(0, m_players.value(name) + playerDelta(line));
    emit logAppended(name, text);
    if (m_players.value(name) != before)
        emit stateChanged(name);
}

QString ServerManager::start(const QString& name)
{
    if (isRunning(name))
        return {};
    auto dir = serverDir(name);
    if (!QFile::exists(FS::PathCombine(dir, "server.jar")))
        return tr("Server '%1' has no server.jar.").arg(name);

    auto java = javaForMajor(metadata(name).value("javaMajor").toInt(8));
    auto process = new QProcess(this);
    process->setWorkingDirectory(dir);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyRead, this,
            [this, name, process]
            { append(name, QString::fromLocal8Bit(process->readAll())); });
    connect(process, &QProcess::finished, this,
            [this, name, process](int code, QProcess::ExitStatus)
            {
                append(name, tr("\n[Siftium] Server stopped (exit code %1).\n")
                                 .arg(code));
                stopped(name, process);
            });
    connect(process, &QProcess::errorOccurred, this,
            [this, name, process](QProcess::ProcessError error)
            {
                if (error != QProcess::FailedToStart)
                    return;
                append(name, tr("\n[Siftium] Could not start Java: %1\n")
                                 .arg(process->errorString()));
                stopped(name, process);
            });

    m_processes.insert(name, process);
    m_started.insert(name, QDateTime::currentDateTimeUtc());
    append(name, tr("[Siftium] Starting %1 with %2\n").arg(name, java));
    // shortcut: fixed 2 GB heap, add a per-server setting when users ask.
    process->start(java, {"-Xmx2G", "-jar", "server.jar", "nogui"});
    emit stateChanged(name);
    return {};
}

void ServerManager::stopped(const QString& name, QProcess* process)
{
    m_processes.remove(name);
    m_players.remove(name);
    m_started.remove(name);
    m_partialLines.remove(name);
    process->deleteLater();
    m_addresses.remove(name);
    if (m_addresses.isEmpty())
        m_playit->stopAgent();
    emit stateChanged(name);
}

QJsonObject ServerManager::metadata(const QString& name) const
{
    QFile file(FS::PathCombine(serverDir(name), METADATA_FILE));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool ServerManager::writeMetadata(const QString& name, const QJsonObject& data)
{
    try
    {
        FS::write(FS::PathCombine(serverDir(name), METADATA_FILE),
                  QJsonDocument(data).toJson());
        return true;
    }
    catch (const Exception& e)
    {
        qWarning() << "Could not save server metadata:" << e.cause();
        return false;
    }
}

QString ServerManager::version(const QString& name) const
{
    return metadata(name).value("version").toString();
}

int ServerManager::players(const QString& name) const
{
    return m_players.value(name);
}

QDateTime ServerManager::startedAt(const QString& name) const
{
    return m_started.value(name);
}

int ServerManager::playerDelta(const QString& logLine)
{
    // "[12:00:00] [Server thread/INFO]: Steve joined the game". Player names
    // are letters, digits and _, so chat like "<sam> joined the game" doesn't
    // match.
    static const QRegularExpression joined(
        R"(\]: [A-Za-z0-9_]{1,16} joined the game\s*$)");
    static const QRegularExpression left(
        R"(\]: [A-Za-z0-9_]{1,16} left the game\s*$)");
    if (joined.match(logLine).hasMatch())
        return 1;
    if (left.match(logLine).hasMatch())
        return -1;
    return 0;
}

QString ServerManager::propertiesPath(const QString& name) const
{
    return FS::PathCombine(serverDir(name), "server.properties");
}

QString ServerManager::property(const QString& name, const QString& key,
                                const QString& fallback) const
{
    QFile file(propertiesPath(name));
    if (file.open(QIODevice::ReadOnly))
    {
        for (auto& [k, value] :
             parseProperties(QString::fromUtf8(file.readAll())))
        {
            if (k == key && !value.isEmpty())
                return value;
        }
    }
    return fallback;
}

int ServerManager::port(const QString& name) const
{
    int port = property(name, "server-port").toInt();
    return port > 0 ? port : 25565;
}

bool ServerManager::sharesOnline(const QString& name) const
{
    return metadata(name).value("playit").toBool();
}

void ServerManager::setSharesOnline(const QString& name, bool share)
{
    auto data = metadata(name);
    data.insert("playit", share);
    writeMetadata(name, data);
}

QString ServerManager::publicAddress(const QString& name) const
{
    return m_addresses.value(name);
}

void ServerManager::sharedAt(const QString& name, const QString& address)
{
    if (!isRunning(name))
        return;
    m_addresses.insert(name, address);
    m_playit->startAgent();
    append(name, tr("[Siftium] Shared online with playit.gg, players can join "
                    "at %1\n")
                     .arg(address));
    emit stateChanged(name);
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

QString ServerManager::removeServer(const QString& name)
{
    if (!servers().contains(name))
        return tr("Server '%1' does not exist.").arg(name);

    // Windows refuses to delete files a running server still has open, so
    // shut it down first, the same way the destructor does.
    if (auto process = m_processes.value(name))
    {
        process->write("stop\n");
        if (!process->waitForFinished(30000))
        {
            process->kill();
            process->waitForFinished(5000);
        }
    }

    auto dir = serverDir(name);
    if (!FS::deletePath(dir))
        return tr("Could not delete the folder:\n%1\n\nClose anything that "
                  "has files in it open and try again.")
            .arg(dir);

    // stopped() already cleaned up if the server was running; these are
    // harmless otherwise and cover a server that was never started.
    m_logs.remove(name);
    m_addresses.remove(name);
    m_players.remove(name);
    m_started.remove(name);
    m_partialLines.remove(name);
    emit stateChanged(name);
    return {};
}

// Java .properties escapes, as written by Properties.store().
static QString unescapeProperty(const QString& text)
{
    QString result;
    for (qsizetype i = 0; i < text.size(); ++i)
    {
        if (text[i] != '\\' || i + 1 >= text.size())
        {
            result += text[i];
            continue;
        }
        auto c = text[++i];
        if (c == 'u' && i + 4 < text.size())
        {
            bool ok = false;
            auto code = text.mid(i + 1, 4).toUShort(&ok, 16);
            if (ok)
            {
                result += QChar(code);
                i += 4;
                continue;
            }
        }
        result += c == 't' ? QChar('\t') : c == 'n' ? QChar('\n') : c;
    }
    return result;
}

static QString escapePropertyValue(const QString& value)
{
    QString result;
    for (qsizetype i = 0; i < value.size(); ++i)
    {
        auto c = value[i];
        if (c == '\n')
            result += "\\n";
        else if (c == '\t')
            result += "\\t";
        else
        {
            if (c == '\\' || c == ':' || c == '=' || c == '#' || c == '!' ||
                (c == ' ' && i == 0))
                result += '\\';
            result += c;
        }
    }
    return result;
}

// shortcut: one key=value per line, no line continuations; Minecraft never
// writes those in server.properties.
static bool splitProperty(const QString& line, QString* key, QString* value)
{
    auto trimmed = line.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith('#') || trimmed.startsWith('!'))
        return false;
    qsizetype sep = -1;
    for (qsizetype i = 0; i < trimmed.size(); ++i)
    {
        if (trimmed[i] == '\\')
            ++i;
        else if (trimmed[i] == '=' || trimmed[i] == ':')
        {
            sep = i;
            break;
        }
    }
    *key = unescapeProperty(sep < 0 ? trimmed : trimmed.left(sep).trimmed());
    *value = sep < 0 ? QString()
                     : unescapeProperty(trimmed.mid(sep + 1).trimmed());
    return true;
}

QList<QPair<QString, QString>> parseProperties(const QString& text)
{
    QList<QPair<QString, QString>> result;
    QString key, value;
    for (auto& line : text.split('\n'))
    {
        if (splitProperty(line, &key, &value))
            result.append({key, value});
    }
    return result;
}

QString updateProperties(const QString& text,
                         const QList<QPair<QString, QString>>& values)
{
    QHash<QString, QString> pending;
    QStringList order;
    for (auto& [key, value] : values)
    {
        if (!pending.contains(key))
            order << key;
        pending.insert(key, value);
    }

    QString normalized = text;
    normalized.remove('\r');
    QStringList lines = normalized.split('\n');
    if (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();
    QString key, value;
    for (auto& line : lines)
    {
        if (splitProperty(line, &key, &value) && pending.contains(key))
            line = key + "=" + escapePropertyValue(pending.take(key));
    }
    for (auto& key : order)
    {
        if (pending.contains(key))
            lines << key + "=" + escapePropertyValue(pending.take(key));
    }
    return lines.join('\n') + '\n';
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
