#pragma once

#include "spotify/SpotifyTypes.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTcpServer>
#include <QTimer>
#include <QVariantList>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtQml/qqmlregistration.h>

#include <QCoroTask>

class QJSEngine;
class QQmlEngine;
class QTcpSocket;

namespace swift {

class PlaybackController;
class SpotifySession;

/// a jam of swift's own on the wi-fi, across music sources: someone with
/// spotify and someone with jellyfin listen to one queue together. one phone
/// hosts it and keeps the queue and the clock; the others find it on the
/// wi-fi by themselves and follow. every song is looked up in each one's own
/// source by its title and artist; who does not have it hears nothing until
/// the next. the host chooses whether everyone hears it on their own phone,
/// or only the host's device plays and the others add songs and steer.
class WifiJam : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(State state READ state NOTIFY changed FINAL)
    Q_PROPERTY(bool active READ isActive NOTIFY changed FINAL)
    Q_PROPERTY(bool isHost READ isHost NOTIFY changed FINAL)
    Q_PROPERTY(Problem problem READ problem NOTIFY changed FINAL)
    Q_PROPERTY(QString jamName READ jamName NOTIFY changed FINAL)
    /// everyone hears it on their own device; else only the host's plays
    Q_PROPERTY(bool everyoneHears READ everyoneHears NOTIFY changed FINAL)
    /// {id, name, service, isHost, isMe, canAdd, canControl}
    Q_PROPERTY(QVariantList members READ members NOTIFY changed FINAL)
    /// the current song and what comes after: {name, artists, artworkUrl, by, current}
    Q_PROPERTY(QVariantList queue READ queue NOTIFY changed FINAL)
    Q_PROPERTY(bool playing READ isPlaying NOTIFY changed FINAL)
    /// the current song is not in this person's music
    Q_PROPERTY(bool missing READ isMissing NOTIFY changed FINAL)
    Q_PROPERTY(bool canAdd READ canAdd NOTIFY changed FINAL)
    Q_PROPERTY(bool canControl READ canControl NOTIFY changed FINAL)
    /// what a new guest may, set by the host: by default everything
    Q_PROPERTY(bool guestsAdd READ guestsAdd WRITE setGuestsAdd NOTIFY changed FINAL)
    Q_PROPERTY(bool guestsControl READ guestsControl WRITE setGuestsControl NOTIFY changed FINAL)
    /// jams on the wi-fi: {name, address, members, everyoneHears}
    Q_PROPERTY(QVariantList found READ found NOTIFY foundChanged FINAL)
    Q_PROPERTY(bool searching READ searching NOTIFY foundChanged FINAL)
    /// people in spotify's own app can join through a spotify jam on this
    /// phone: for a host with spotify
    Q_PROPERTY(bool canBridge READ canBridge NOTIFY changed FINAL)
    Q_PROPERTY(bool bridged READ isBridged NOTIFY changed FINAL)
    /// the spotify jam's link once it is open, for its qr code and to share
    Q_PROPERTY(QString bridgeLink READ bridgeLink NOTIFY changed FINAL)
    Q_PROPERTY(QString bridgeError READ bridgeError NOTIFY changed FINAL)

public:
    enum State { Off, Joining, Joined, Hosting };
    Q_ENUM(State)
    enum Problem { NoProblem, Unreachable, Ended, NoNetwork, NotAllowed };
    Q_ENUM(Problem)

    static constexpr quint16 kPort = 47802;

    WifiJam(SpotifySession *session, PlaybackController *player, QObject *parent);
    ~WifiJam() override;

    static WifiJam *create(QQmlEngine *, QJSEngine *);
    static WifiJam *instance();

    State state() const { return m_state; }
    bool isActive() const { return m_state == Joined || m_state == Hosting; }
    bool isHost() const { return m_state == Hosting; }
    Problem problem() const { return m_problem; }
    QString jamName() const { return m_jamName; }
    bool everyoneHears() const { return m_everyone; }
    QVariantList members() const;
    QVariantList queue() const;
    bool isPlaying() const { return m_playing; }
    bool isMissing() const;
    bool canAdd() const { return rights(m_ownId).first; }
    bool canControl() const { return rights(m_ownId).second; }
    bool guestsAdd() const { return m_guestsAdd; }
    void setGuestsAdd(bool on);
    bool guestsControl() const { return m_guestsControl; }
    void setGuestsControl(bool on);
    QVariantList found() const { return m_found; }
    bool searching() const { return m_searchTimer.isActive(); }
    bool canBridge() const;
    bool isBridged() const { return m_bridge; }
    QString bridgeLink() const;
    QString bridgeError() const;

    /// looks for jams on the wi-fi for a few seconds
    Q_INVOKABLE void search();
    /// a jam of this phone's, starting with what plays now
    Q_INVOKABLE void host(bool everyoneHears);
    Q_INVOKABLE void join(const QString &address);
    /// leaves; the host ends it for everyone
    Q_INVOKABLE void leave();
    Q_INVOKABLE bool canAddSong(const swift::Song &song) const;
    Q_INVOKABLE void add(const swift::Song &song);
    Q_INVOKABLE void toggle() { command(QStringLiteral("toggle"), 0); }
    Q_INVOKABLE void next() { command(QStringLiteral("next"), 0); }
    Q_INVOKABLE void previous() { command(QStringLiteral("previous"), 0); }
    /// opens a spotify jam that plays this jam, for spotify's app to join
    Q_INVOKABLE void openBridge();
    Q_INVOKABLE void closeBridge();
    /// the host's say over one guest
    Q_INVOKABLE void setRights(const QString &memberId, bool canAdd, bool canControl);

    /// how well a song found matches the one wanted: < 0 not at all
    static int matchScore(const Song &wanted, const Song &found);
    /// for tests: the port the host listens on (kPort, unless taken)
    quint16 port() const { return m_http.serverPort(); }
    /// for tests: joins at a port other than kPort
    void joinAt(const QString &address, quint16 port);
    /// for tests: lists the jam at this address, as the search would
    void probe(const QString &address, quint16 port = kPort);

signals:
    void changed();
    void foundChanged();
    /// a song this person put into the jam
    void songAdded(const swift::Song &song);

private:
    struct Member {
        QString id;
        QString name;
        QString service;
        bool canAdd = true;
        bool canControl = true;
        QPointer<QWebSocket> socket;
    };
    struct Entry {
        QString key;
        Song song;
        /// the source it was added from, and its server for jellyfin
        QString service;
        QString server;
        QString by;
    };

    void enter(State state, Problem problem = NoProblem);
    QString ownName() const;
    QString ownService() const;
    QString ownServer() const;
    QPair<bool, bool> rights(const QString &memberId) const;
    void command(const QString &action, int positionMs);
    bool steer(const QString &action, int positionMs);
    // the host's side
    void serve(QTcpSocket *socket);
    void welcome(QWebSocket *socket);
    void guestMessage(QWebSocket *socket, const QString &text);
    void apply(const QString &memberId, const QString &action, int positionMs);
    void addEntry(const Song &song, const QString &service, const QString &server, const QString &by);
    void advance();
    void setClock(bool playing, qint64 positionMs);
    void broadcast();
    QJsonObject stateMessage() const;
    // a guest's side
    void hostMessage(const QString &text);
    // everyone's: the own player follows the jam
    qint64 position() const;
    void follow();
    QCoro::Task<> resolve(Entry entry);
    void stopAll();
    // the bridge to a spotify jam
    void followDevice(const Entry &entry, const Song &song, qint64 at);
    void feedDevice();
    void takeFromSpotify();
    QString resolvedUri(int index) const;
    QList<Member> spotifyAppMembers() const;

    SpotifySession *m_session;
    PlaybackController *m_player;
    State m_state = Off;
    Problem m_problem = NoProblem;
    QString m_ownId;
    QString m_jamName;
    bool m_everyone = true;
    bool m_guestsAdd = true;
    bool m_guestsControl = true;

    QList<Member> m_members;
    QList<Entry> m_queue;
    int m_index = -1;
    bool m_playing = false;
    /// the clock: where the song was at m_since
    qint64 m_basePosition = 0;
    qint64 m_since = 0;
    QElapsedTimer m_clock;
    QTimer m_end;
    QTimer m_heartbeat;
    QTimer m_followTimer;

    /// songs looked up in the own source, by entry key; invalid = not there
    QHash<QString, Song> m_resolved;
    QSet<QString> m_resolving;
    /// the entry the own player was last put on, so a song of the person's
    /// own choosing is not taken away again
    QString m_applied;
    bool m_applying = false;

    /// the host's songs play on the own spotify device, in a spotify jam
    bool m_bridge = false;
    bool m_bridgeSeen = false;
    bool m_bridgeAsked = false;
    bool m_wasOnDevice = false;
    /// the jam's clock as the device was last set to it
    int m_clockRev = 0;
    int m_deviceRev = -1;
    QString m_bridgeError;
    /// what the device was told last, so its changes from spotify's app
    /// are told apart from the jam's own
    QElapsedTimer m_lastDeviceCommand;
    /// songs in the spotify jam's queue, in order, as far as swift knows:
    /// passed on from here, or added in spotify's app
    struct Queued {
        QString uri;
        qint64 since;
    };
    QList<Queued> m_deviceQueue;
    QSet<QString> m_fed;

    QTcpServer m_http;
    QWebSocketServer m_server {QStringLiteral("swift-jam"), QWebSocketServer::NonSecureMode};
    QWebSocket m_host;
    bool m_leaving = false;

    QNetworkAccessManager m_network;
    QVariantList m_found;
    QSet<QString> m_probed;
    QTimer m_searchTimer;
};

} // namespace swift
