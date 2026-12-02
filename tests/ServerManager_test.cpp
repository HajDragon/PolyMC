#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>

#include <servers/PlayitManager.h>
#include <servers/ServerManager.h>

class ServerManagerTest : public QObject
{
    Q_OBJECT

private slots:
    void test_isValidName()
    {
        QVERIFY(ServerManager::isValidName("My Server"));
        QVERIFY(ServerManager::isValidName("a"));
        QVERIFY(ServerManager::isValidName("survival-1.21_v2"));
        QVERIFY(!ServerManager::isValidName(""));
        QVERIFY(!ServerManager::isValidName(".."));
        QVERIFY(!ServerManager::isValidName("../evil"));
        QVERIFY(!ServerManager::isValidName("a/b"));
        QVERIFY(!ServerManager::isValidName("trailing."));
        QVERIFY(!ServerManager::isValidName(" padded"));
        QVERIFY(!ServerManager::isValidName(QString(41, 'a')));
    }

    void test_parseServerDownload()
    {
        auto parsed = parseServerDownload(
            "{\"downloads\":{\"server\":{\"url\":\"https://x/server.jar\","
            "\"sha1\":\"abc123\"}},"
            "\"javaVersion\":{\"majorVersion\":21}}");
        QCOMPARE(parsed.jarUrl, QString("https://x/server.jar"));
        QCOMPARE(parsed.sha1, QString("abc123"));
        QCOMPARE(parsed.javaMajor, 21);

        auto noServer = parseServerDownload("{\"downloads\":{}}");
        QVERIFY(noServer.jarUrl.isEmpty());
        QCOMPARE(noServer.javaMajor, 8);
    }

    // A failed create must never delete a folder that was already there.
    void test_createKeepsExistingFolder()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto world = dir.filePath("world.dat");
        QFile file(world);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();

        CreateServerTask task(dir.path(), "1.0", "https://invalid.invalid/");
        task.start();
        QVERIFY(!task.wasSuccessful());
        QVERIFY(QFile::exists(world));
    }

    void test_playerDelta()
    {
        QCOMPARE(ServerManager::playerDelta(
                     "[02:02:41] [Server thread/INFO]: arshia joined the game"),
                 1);
        QCOMPARE(ServerManager::playerDelta(
                     "[02:03:49] [Server thread/INFO]: Sam_2 left the game\r"),
                 -1);
        // Chat quoting the phrase is not a join.
        QCOMPARE(ServerManager::playerDelta(
                     "[02:04:00] [Server thread/INFO]: <sam> joined the game"),
                 0);
        QCOMPARE(ServerManager::playerDelta(
                     "[02:04:00] [Server thread/INFO]: Done (0.192s)!"),
                 0);
    }

    void test_parseProperties()
    {
        auto parsed = parseProperties(
            "#Minecraft server properties\n"
            "motd=A Minecraft Server\n"
            "resource-pack=https\\://example.com/pack.zip\n"
            "level-seed=\n"
            "server-port=25570\r\n");
        QCOMPARE(parsed.size(), 4);
        QCOMPARE(parsed[0].first, QString("motd"));
        QCOMPARE(parsed[0].second, QString("A Minecraft Server"));
        QCOMPARE(parsed[1].second, QString("https://example.com/pack.zip"));
        QCOMPARE(parsed[2].second, QString());
        QCOMPARE(parsed[3].second, QString("25570"));
    }

    void test_updateProperties()
    {
        auto text = QString(
            "#comment\n"
            "motd=Old\n"
            "pvp=true\n");
        auto updated = updateProperties(
            text, {{"motd", "My: Server"}, {"pvp", "true"}, {"new-key", "1"}});
        QCOMPARE(updated, QString("#comment\n"
                                  "motd=My\\: Server\n"
                                  "pvp=true\n"
                                  "new-key=1\n"));
        // What we write reads back as what the user typed.
        QCOMPARE(parseProperties(updated)[0].second, QString("My: Server"));
    }

    void test_parseSecret()
    {
        QCOMPARE(PlayitManager::parseSecret("abc123\n"), QString("abc123"));
        QCOMPARE(PlayitManager::parseSecret("secret_key = \"abc123\"\n"),
                 QString("abc123"));
        QVERIFY(PlayitManager::parseSecret("").isEmpty());
        QVERIFY(PlayitManager::parseSecret("other = \"x\"\n").isEmpty());
    }

    void test_tunnelAddress()
    {
        auto list = QJsonDocument::fromJson(
                        "{\"status\":\"success\",\"data\":{\"tunnels\":["
                        "{\"id\":\"a\",\"tunnel_type\":\"minecraft-java\","
                        "\"port_type\":\"tcp\",\"alloc\":{\"status\":\"allocated\","
                        "\"data\":{\"assigned_domain\":\"fun.joinmc.link\"}},"
                        "\"origin\":{\"data\":{\"local_port\":25565}}},"
                        "{\"id\":\"b\",\"tunnel_type\":\"minecraft-java\","
                        "\"port_type\":\"tcp\",\"alloc\":{\"status\":\"pending\"},"
                        "\"origin\":{\"data\":{\"local_port\":25570}}},"
                        "{\"id\":\"c\",\"tunnel_type\":\"minecraft-java\","
                        "\"port_type\":\"tcp\",\"alloc\":{\"status\":\"allocated\","
                        "\"data\":{\"assigned_domain\":\"cached.joinmc.link\"}},"
                        "\"origin\":{\"data\":{}}}"
                        "]}}")
                        .object();
        QCOMPARE(PlayitManager::tunnelAddress(list, 25565),
                 QString("fun.joinmc.link"));
        // Pending: exists, but has no address yet.
        QVERIFY(PlayitManager::tunnelAddress(list, 25570).isEmpty());
        QVERIFY(PlayitManager::hasTunnel(list, 25570));
        QVERIFY(!PlayitManager::hasTunnel(list, 25580));
        // Several Java tunnels: one without a local port matches nothing.
        QVERIFY(PlayitManager::tunnelAddress(list, 25580).isEmpty());

        // The agent's only Java tunnel is used even without a local port.
        auto single = QJsonDocument::fromJson(
                          "{\"data\":{\"tunnels\":[{\"id\":\"c\","
                          "\"tunnel_type\":\"minecraft-java\",\"alloc\":{"
                          "\"status\":\"allocated\",\"data\":{"
                          "\"assigned_domain\":\"only.joinmc.link\"}},"
                          "\"origin\":{\"data\":{}}}]}}")
                          .object();
        QCOMPARE(PlayitManager::tunnelAddress(single, 25565),
                 QString("only.joinmc.link"));
    }
};

QTEST_GUILESS_MAIN(ServerManagerTest)

#include "ServerManager_test.moc"
