#pragma once

#include "core/Async.h"
#include "library/SongListModel.h"
#include "spotify/SpotifyTypes.h"

#include <QAbstractListModel>
#include <QHash>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <QCoroTask>

class QQmlEngine;
class QJSEngine;

namespace swift {


class SpotifySession;

/// who is in the jam (JamSession::members)
class JamMemberModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Members come from the jam.")

    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)

public:
    struct Member {
        QString id;
        QString name;
        QUrl imageUrl;
        bool isCurrentUser = false;
        bool isOwner = false;
        bool controls = false;

        bool operator==(const Member &) const = default;
    };

    enum Role {
        NameRole = Qt::UserRole + 1,
        ImageUrlRole,
        IsCurrentUserRole,
        IsOwnerRole,
        ControlsRole,
    };

    explicit JamMemberModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_members.size()); }
    void setMembers(const QList<Member> &members);

signals:
    void countChanged();

private:
    QList<Member> m_members;
};

/// spotify's jam: listening together, everyone adding to one queue. the jam
/// is the account's, kept by spotify (social-connect), and plays on its
/// host's device; its queue is that device's. swift shows it, starts,
/// joins, leaves or ends it, adds songs to it and steers what it plays.
///
/// spotify tells nothing of a jam as it changes, so it is asked again every
/// few seconds while the jam panel is open, and now and then otherwise.
/// this goes through spotify's own unpublished service, measured by hand:
/// it may change without notice.
class JamSession : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Jam)
    QML_SINGLETON

    Q_PROPERTY(bool available READ isAvailable NOTIFY availableChanged FINAL)
    Q_PROPERTY(bool active READ isActive NOTIFY changed FINAL)
    Q_PROPERTY(bool busy READ isBusy NOTIFY busyChanged FINAL)
    Q_PROPERTY(bool checked READ isChecked NOTIFY changed FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    Q_PROPERTY(bool isOwner READ isOwner NOTIFY changed FINAL)
    Q_PROPERTY(bool canControl READ canControl NOTIFY changed FINAL)
    Q_PROPERTY(QString inviteLink READ inviteLink NOTIFY changed FINAL)
    Q_PROPERTY(QString hostDeviceName READ hostDeviceName NOTIFY changed FINAL)
    Q_PROPERTY(QString hostDeviceType READ hostDeviceType NOTIFY changed FINAL)
    Q_PROPERTY(int maxMembers READ maxMembers NOTIFY changed FINAL)
    Q_PROPERTY(swift::JamMemberModel *members READ members CONSTANT FINAL)
    Q_PROPERTY(bool hasNowPlaying READ hasNowPlaying NOTIFY playerChanged FINAL)
    Q_PROPERTY(swift::Song nowPlaying READ nowPlaying NOTIFY playerChanged FINAL)
    Q_PROPERTY(bool paused READ isPaused NOTIFY playerChanged FINAL)
    Q_PROPERTY(swift::SongListModel *upNext READ upNext CONSTANT FINAL)
    /// the jam panel is open: the jam is asked after every few seconds
    Q_PROPERTY(bool watching READ isWatching WRITE setWatching NOTIFY watchingChanged FINAL)

public:
    explicit JamSession(SpotifySession *session, QObject *parent = nullptr);
    ~JamSession() override;

    static JamSession *instance();
    static JamSession *create(QQmlEngine *, QJSEngine *);

    bool isAvailable() const;
    bool isActive() const { return !m_sessionId.isEmpty(); }
    bool isBusy() const { return m_busy; }
    bool isChecked() const { return m_checked; }
    QString error() const { return m_error; }
    bool isOwner() const { return m_isOwner; }
    bool canControl() const { return m_canControl; }
    QString inviteLink() const;
    QString hostDeviceName() const { return m_hostDeviceName; }
    QString hostDeviceType() const { return m_hostDeviceType; }
    int maxMembers() const { return m_maxMembers; }
    JamMemberModel *members() const { return m_members; }
    bool hasNowPlaying() const { return m_nowPlaying.isValid(); }
    Song nowPlaying() const { return m_nowPlaying; }
    bool isPaused() const { return m_paused; }
    SongListModel *upNext() const { return m_upNext; }
    bool isWatching() const { return m_watching; }
    void setWatching(bool watching);

    /// a jam of the account's own, playing on its active device
    Q_INVOKABLE void start();
    /// joins the jam a link ("open.spotify.com/socialsession/…",
    /// "spotify:socialsession:…") or its code leads to
    Q_INVOKABLE void join(const QString &linkOrCode);
    /// ends the jam for everyone when it is the account's own, else leaves it
    Q_INVOKABLE void leave();
    Q_INVOKABLE void addSong(const swift::Song &song);
    Q_INVOKABLE bool canAdd(const swift::Song &song) const;
    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void skipNext();
    Q_INVOKABLE void skipPrevious();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void clearError();

    /// what was queued in the jam (by anyone, in spotify's app too) and is
    /// still to come, in order; not what the player would go on with by itself
    QStringList queuedUris() const { return m_queuedUris; }
    /// adds to the jam's queue without telling the person (a wi-fi jam's own
    /// songs, passed on)
    void queueQuietly(const Song &song);
    /// the jam's code in a link, a uri or alone
    static QString codeFrom(const QString &linkOrCode);

signals:
    void availableChanged();
    void changed();
    void playerChanged();
    void busyChanged();
    void errorChanged();
    void watchingChanged();
    /// a song went into the jam's queue
    void songAdded(const swift::Song &song);

private:
    struct Answer {
        int status = 0;
        QString body;
    };

    QCoro::Task<Answer> ask(QString request);
    QCoro::Task<> runRefresh(CancelToken token);
    QCoro::Task<> runAction(QString request, QString failure, bool forgetJam);
    QCoro::Task<> runCommand(QString endpoint, QJsonObject extra, QString failure, std::optional<Song> added);
    QCoro::Task<QString> deviceId();
    void adoptSession(const QJsonObject &session);
    void forgetSession();
    void adoptPlayer(const QJsonObject &cluster);
    QCoro::Task<> resolveSongs(QStringList uris, CancelToken token);
    void setBusy(bool busy);
    void setError(const QString &error);
    void reschedule();

    SpotifySession *m_session;
    JamMemberModel *m_members;
    SongListModel *m_upNext;
    QTimer m_poll;
    TaskSlot m_refresh;
    bool m_watching = false;
    bool m_busy = false;
    bool m_checked = false;
    QString m_error;
    QString m_deviceId;

    QString m_sessionId;
    QString m_joinToken;
    bool m_isOwner = false;
    bool m_canControl = false;
    QString m_hostDeviceId;
    QString m_hostDeviceName;
    QString m_hostDeviceType;
    int m_maxMembers = 0;

    Song m_nowPlaying;
    QString m_nowPlayingUri;
    QStringList m_upNextUris;
    QStringList m_queuedUris;
    QString m_activeDeviceSeen;
    QString m_loggedHost;
    bool m_paused = false;
    /// songs already looked up, by uri: the jam is asked after every few
    /// seconds and mostly plays the same ones
    QHash<QString, Song> m_songs;
};

} // namespace swift
