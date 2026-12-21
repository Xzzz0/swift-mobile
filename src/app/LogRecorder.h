#pragma once

#include <QFile>
#include <QMutex>
#include <QObject>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

class QJSEngine;
class QQmlEngine;

namespace swift {

/// a log of everything the app says, recorded on request, to send in when
/// something goes wrong on someone else's phone. it keeps recording over a
/// restart until turned off; passwords, tokens and keys are blacked out as
/// it is written. sent through the share sheet with the system's own log of
/// the app (the core's lines too) and what phone it is.
class LogRecorder : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool recording READ isRecording WRITE setRecording NOTIFY changed FINAL)
    /// how big the log is now, in bytes
    Q_PROPERTY(qint64 size READ size NOTIFY changed FINAL)

public:
    explicit LogRecorder(const QString &directory, QObject *parent = nullptr);
    ~LogRecorder() override;

    static LogRecorder *create(QQmlEngine *, QJSEngine *);

    bool isRecording() const { return m_recording; }
    void setRecording(bool recording);
    qint64 size() const;

    /// the log as one file, ready to send: through the share sheet on a
    /// phone; elsewhere its folder opens
    Q_INVOKABLE void share();
    Q_INVOKABLE void clear();

    /// the report's path, as share() writes it (for tests)
    QString writeReport();
    /// passwords, tokens and keys in a line, blacked out
    static QString redacted(QString line);

signals:
    void changed();

private:
    static void handle(QtMsgType type, const QMessageLogContext &context, const QString &message);
    void write(QtMsgType type, const char *category, const QString &message);
    void applyRules();

    QString m_directory;
    bool m_recording = false;
    mutable QMutex m_mutex;
    QFile m_file;
    /// its size, told now and then while it grows
    QTimer m_grown;
};

} // namespace swift
