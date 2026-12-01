#include <QFile>
#include <QTemporaryDir>
#include <QTest>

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
};

QTEST_GUILESS_MAIN(ServerManagerTest)

#include "ServerManager_test.moc"
