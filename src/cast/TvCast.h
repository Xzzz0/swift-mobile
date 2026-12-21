#pragma once

#include <QHostAddress>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QNetworkInterface>
#include <QPointer>
#include <QSet>
#include <QTcpServer>
#include <QTimer>
#include <QUdpSocket>
#include <QVariantList>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtQml/qqmlregistration.h>

#include <functional>

class QJSEngine;
class QQmlEngine;
class QTcpSocket;

namespace swift {

/// the tv stream mode: the music on a samsung television, in swift's own
/// player. the phone serves a page and the sound; the television, as it comes
/// from the shop, is told through its remote-control channel (the one the
/// smartthings app uses) to open that page in its browser. the first time,
/// the television asks on screen whether to allow swift. while a television
/// listens, the phone itself is silent; when the last one goes, it plays
/// again.
class TvCast : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(State state READ state NOTIFY changed FINAL)
    /// what went wrong, or what to do, in a sentence
    Q_PROPERTY(Problem problem READ problem NOTIFY changed FINAL)
    /// the television streamed to, or being connected
    Q_PROPERTY(QString televisionName READ televisionName NOTIFY changed FINAL)
    /// the page, for typing into a television's browser by hand
    Q_PROPERTY(QString pageUrl READ pageUrl NOTIFY changed FINAL)
    /// the televisions found on the network: {name, address}
    Q_PROPERTY(QVariantList televisions READ televisions NOTIFY televisionsChanged FINAL)
    Q_PROPERTY(bool searching READ searching NOTIFY televisionsChanged FINAL)
    /// pages open on televisions, playing
    Q_PROPERTY(int listeners READ listeners NOTIFY listenersChanged FINAL)

public:
    enum State { Off, Connecting, AskingTelevision, Opening, Streaming };
    Q_ENUM(State)
    /// Untrusted: the television's certificate is not the one met before;
    /// Asleep: it did not wake from standby, so it could not ask
    enum Problem { NoProblem, Unreachable, Refused, NotOpened, NoNetwork, Untrusted, Asleep };
    Q_ENUM(Problem)

    static constexpr quint16 kPagePort = 47801;

    // no default: qml would make a second one of its own instead of asking create()
    explicit TvCast(QObject *parent);
    ~TvCast() override;

    static TvCast *create(QQmlEngine *, QJSEngine *);
    static TvCast *instance();

    State state() const { return m_state; }
    Problem problem() const { return m_problem; }
    QString televisionName() const { return m_televisionName; }
    QString pageUrl() const;
    QVariantList televisions() const { return m_televisions; }
    bool searching() const { return m_searchTimer.isActive(); }
    int listeners() const { return int(m_pages.size()); }

    /// looks for televisions on the network for a few seconds
    Q_INVOKABLE void search();
    /// streams to the television at this address
    Q_INVOKABLE void start(const QString &address);
    /// back to the phone
    Q_INVOKABLE void stop();
    /// after Untrusted: forgets what swift knew of that television (a reset
    /// one has a new certificate) and connects again
    Q_INVOKABLE void trustAgain();
    /// what plays: {title, artists, album, art, durationMs, colors: {base,
    /// primary}, lyrics: [{t, text}], synced}
    Q_INVOKABLE void publishSong(const QVariantMap &song);
    Q_INVOKABLE void publishState(bool playing, double positionMs, double durationMs);

    // for tests: where a television's two ports are, and where the sound
    // comes from (by default the core's, swift_cast_read)
    void setTelevisionPorts(quint16 api, quint16 remote, bool secureRemote);
    void setSoundSource(std::function<qsizetype(float *, qsizetype)> read, std::function<int()> rate,
                        std::function<void(bool)> enable);
    quint16 pagePort() const { return m_http.serverPort(); }
    /// the token a television gave, so it does not ask again
    QString tokenFor(const QString &address) const;
    /// every other address of the own /24 networks, where a television may be
    static QStringList neighbours(const QList<QNetworkAddressEntry> &own);

signals:
    void changed();
    void televisionsChanged();
    void listenersChanged();
    /// the television's remote, or its page: "toggle", "next", "previous"
    void commandReceived(const QString &command);

private:
    void enter(State state, Problem problem = NoProblem);
    bool listen();
    void readDevice(const QString &address, const QByteArray &body);
    void connectRemote();
    void remoteMessage(const QString &message);
    void openPage(int attempt = 0);
    void launchBrowserPlainly(int attempt = 0);
    void pressKey(const char *key);
    void clickAddressBarSoon();
    void typeAddress();
    void wake(const QString &mac);
    void pollUntilOn(int triesLeft);
    void serve(QTcpSocket *socket);
    void addPage(QWebSocket *page);
    void pump();
    void sendToPages(const QJsonObject &message);
    void readSsdp();
    /// asks the address whether it is a samsung television, and lists it
    void probe(const QString &address);
    QHostAddress ownAddressFacing(const QHostAddress &television) const;

    State m_state = Off;
    Problem m_problem = NoProblem;
    QString m_address;
    QString m_televisionName;
    QString m_mac;
    /// the page's own path: only who was told the address gets the sound
    QString m_secret;
    QString m_earlierSecret;
    /// the remote channel's certificate, kept once the television lets swift in
    QString m_certificate;
    bool m_untrusted = false;
    bool m_wasAsleep = false;
    QNetworkAccessManager m_network;
    QWebSocket m_remote;
    bool m_remoteOpen = false;
    QTimer m_askTimer;
    QTimer m_openTimer;
    /// the television's browser came for the page
    bool m_pageAsked = false;
    QTcpServer m_http;
    QWebSocketServer m_pageServer {QStringLiteral("swift"), QWebSocketServer::NonSecureMode};
    QList<QWebSocket *> m_pages;
    QTimer m_pump;
    QJsonObject m_song;
    /// the cover of a song from the phone's own files, served at /art
    QString m_artFile;
    QByteArray m_artBytes;
    bool m_keyboardSeen = false;
    int m_walked = 0;
    int m_typed = 0;
    int m_artCount = 0;
    QJsonObject m_playState;
    int m_sentRate = 0;
    QUdpSocket m_ssdp;
    QTimer m_searchTimer;
    QVariantList m_televisions;
    QSet<QString> m_probed;
    quint16 m_apiPort = 8001;
    quint16 m_remotePort = 8002;
    bool m_secureRemote = true;
    std::function<qsizetype(float *, qsizetype)> m_read;
    std::function<int()> m_rate;
    std::function<void(bool)> m_enable;
    QList<float> m_floats;
};

} // namespace swift
