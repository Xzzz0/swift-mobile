#include "app/LogRecorder.h"

#include <QLoggingCategory>
#include <QTemporaryDir>
#include <QtTest>

using namespace swift;

Q_LOGGING_CATEGORY(lcTest, "swift.test")

class LogRecorderTest : public QObject {
    Q_OBJECT

private slots:
    void secretsAreBlackedOut()
    {
        QVERIFY(!LogRecorder::redacted(QStringLiteral("Authorization: Bearer abc.def-123")).contains(u"abc"));
        QCOMPARE(LogRecorder::redacted(QStringLiteral("sent with Bearer abc.def-123")), QStringLiteral("sent with Bearer ***"));
        QCOMPARE(LogRecorder::redacted(QStringLiteral("GET /x?api_key=s3cret&y=1")), QStringLiteral("GET /x?api_key=***&y=1"));
        QCOMPARE(LogRecorder::redacted(QStringLiteral(R"({"password":"hunter2","name":"quentin"})")),
                 QStringLiteral(R"({"password":"***","name":"quentin"})"));
        QCOMPARE(LogRecorder::redacted(QStringLiteral("refresh_token=AQD9x")), QStringLiteral("refresh_token=***"));
        // what is no secret stays
        QCOMPARE(LogRecorder::redacted(QStringLiteral("television says ms.channel.connect")),
                 QStringLiteral("television says ms.channel.connect"));
    }

    void recordsEverythingUntilOffAndAgainAfterARestart()
    {
        QTemporaryDir directory;
        const QString logs = directory.filePath(QStringLiteral("logs"));
        {
            LogRecorder recorder(logs);
            qCDebug(lcTest) << "before";
            recorder.setRecording(true);
            // swift's own debug lines too, which are off otherwise
            qCDebug(lcTest) << "a detail with token=abc";
            qCWarning(lcTest) << "it went wrong";
        }
        // still on after a restart
        LogRecorder again(logs);
        QVERIFY(again.isRecording());
        qCInfo(lcTest) << "after the restart";
        again.setRecording(false);
        qCInfo(lcTest) << "not recorded";

        const QString report = again.writeReport();
        QFile file(report);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(file.readAll());
        QVERIFY(text.startsWith(QStringLiteral("Swift ")));
        QVERIFY(text.contains(QStringLiteral("D swift.test: a detail with token=***")));
        QVERIFY(text.contains(QStringLiteral("W swift.test: it went wrong")));
        QVERIFY(text.contains(QStringLiteral("after the restart")));
        QVERIFY(!text.contains(QStringLiteral("before")));
        QVERIFY(!text.contains(QStringLiteral("not recorded")));
        QVERIFY(!text.contains(QStringLiteral("abc")));
        QVERIFY(again.size() > 0);
        again.clear();
        QCOMPARE(again.size(), 0);
    }
};

QTEST_GUILESS_MAIN(LogRecorderTest)
#include "tst_logrecorder.moc"
