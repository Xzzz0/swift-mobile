#include "cast/TvCast.h"

#include "app/Settings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTcpSocket>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

extern "C" {
#include "swift_core.h"
}

Q_LOGGING_CATEGORY(lcCast, "swift.cast")

namespace swift {

namespace {

TvCast *s_instance = nullptr;

constexpr int kPumpMs = 25;
/// a tenth of a second of stereo at 48 khz, the most sent at once
constexpr qsizetype kChunkFloats = 9'600;
/// how long a way of opening the browser gets before the next is tried
constexpr int kNextWayMs = 5'000;
/// how long a television gets to show its page: every way, then the address
constexpr int kOpenMs = 3 * kNextWayMs;
/// a remote channel with no answer this long is waiting for the person
constexpr int kAskMs = 1'500;
// awake a samsung answers as both; asleep (standby) only as a dial receiver
constexpr const char *kSsdpTargets[] = {"urn:samsung.com:device:RemoteControlReceiver:1",
                                        "urn:dial-multiscreen-org:device:dialreceiver:1"};

QString deviceName()
{
    return QStringLiteral("Swift");
}

QByteArray response(int status, const QByteArray &type, const QByteArray &body)
{
    const QByteArray reason = status == 200 ? "OK" : "Not Found";
    return "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\nContent-Type: " + type
         + "\r\nContent-Length: " + QByteArray::number(body.size())
         + "\r\nCache-Control: no-cache\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n" + body;
}

QString fontPath()
{
    const QString applicationDirectory = QCoreApplication::applicationDirPath();
    const QStringList candidates {
#ifdef Q_OS_ANDROID
        QStringLiteral("assets:/fonts/"),
#endif
        applicationDirectory + QStringLiteral("/../share/swift/fonts/"),
        applicationDirectory + QStringLiteral("/fonts/"),
#ifdef SWIFT_BUILD_FONT_DIRECTORY
        QStringLiteral(SWIFT_BUILD_FONT_DIRECTORY "/"),
#endif
    };
    for (const QString &directory : candidates) {
        const QString path = QDir::cleanPath(directory + QStringLiteral("GoogleSansFlex.ttf"));
        if (QFile::exists(path)) {
            return path;
        }
    }
    return {};
}

} // namespace

TvCast::TvCast(QObject *parent)
    : QObject(parent)
    , m_read([](float *out, qsizetype capacity) { return qsizetype(swift_cast_read(out, size_t(capacity))); })
    , m_rate([] { return int(swift_cast_rate()); })
    , m_enable([](bool on) { swift_cast_set_enabled(on); })
{
    if (!s_instance) {
        s_instance = this;
    }
    m_floats.resize(kChunkFloats);
    m_pump.setInterval(kPumpMs);
    m_pump.setTimerType(Qt::PreciseTimer);
    connect(&m_pump, &QTimer::timeout, this, &TvCast::pump);
    connect(&m_http, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket *socket = m_http.nextPendingConnection()) {
            serve(socket);
        }
    });
    connect(&m_pageServer, &QWebSocketServer::newConnection, this, [this] {
        while (QWebSocket *page = m_pageServer.nextPendingConnection()) {
            addPage(page);
        }
    });

    m_askTimer.setSingleShot(true);
    m_askTimer.setInterval(kAskMs);
    connect(&m_askTimer, &QTimer::timeout, this, [this] {
        if (m_state == Connecting) {
            enter(AskingTelevision);
        }
    });
    m_openTimer.setSingleShot(true);
    m_openTimer.setInterval(kOpenMs);
    connect(&m_openTimer, &QTimer::timeout, this, [this] {
        // the page did not come: the person can still type its address
        if (m_state == Opening) {
            enter(Opening, NotOpened);
        }
    });

    connect(&m_remote, &QWebSocket::connected, this, [this] {
        m_remoteOpen = true;
        m_askTimer.start();
    });
    connect(&m_remote, &QWebSocket::disconnected, this, [this] {
        const bool wasOpen = std::exchange(m_remoteOpen, false);
        m_askTimer.stop();
        // refused before it ever let swift in
        if (m_state == Connecting || m_state == AskingTelevision) {
            enter(Off, m_untrusted ? Untrusted : wasOpen ? Refused : Unreachable);
        }
    });
    connect(&m_remote, &QWebSocket::textMessageReceived, this, &TvCast::remoteMessage);
    connect(&m_remote, &QWebSocket::sslErrors, this, [this](const QList<QSslError> &) {
        // samsung signs each television's certificate for itself, so no
        // authority vouches for it. as ssh does, the one met first is kept,
        // and a different one is refused
        const QString seen = QString::fromLatin1(
            m_remote.sslConfiguration().peerCertificate().digest(QCryptographicHash::Sha256).toHex());
        Settings *settings = Settings::instance();
        const QString kept = settings ? settings->value(QStringLiteral("tvCertificates/") + m_address).toString() : QString();
        if (seen.isEmpty() || (!kept.isEmpty() && kept != seen)) {
            qCWarning(lcCast) << "the television at" << m_address << "shows another certificate than before";
            m_untrusted = true;
            return;
        }
        m_certificate = seen;
        m_remote.ignoreSslErrors();
    });

    m_searchTimer.setSingleShot(true);
    m_searchTimer.setInterval(6'000);
    connect(&m_searchTimer, &QTimer::timeout, this, [this] {
        m_ssdp.close();
        emit televisionsChanged();
    });
    connect(&m_ssdp, &QUdpSocket::readyRead, this, &TvCast::readSsdp);
}

TvCast::~TvCast()
{
    if (!m_pages.isEmpty() && m_enable) {
        m_enable(false);
    }
    for (QWebSocket *page : std::as_const(m_pages)) {
        page->disconnect(this);
    }
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

TvCast *TvCast::create(QQmlEngine *, QJSEngine *)
{
    // the app makes its own; a test's engine gets one it then owns
    if (!s_instance) {
        return new TvCast(nullptr);
    }
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

TvCast *TvCast::instance()
{
    return s_instance;
}

void TvCast::setTelevisionPorts(quint16 api, quint16 remote, bool secureRemote)
{
    m_apiPort = api;
    m_remotePort = remote;
    m_secureRemote = secureRemote;
}

void TvCast::setSoundSource(std::function<qsizetype(float *, qsizetype)> read, std::function<int()> rate,
                            std::function<void(bool)> enable)
{
    m_read = std::move(read);
    m_rate = std::move(rate);
    m_enable = std::move(enable);
}

void TvCast::enter(State state, Problem problem)
{
    if (m_state == state && m_problem == problem) {
        return;
    }
    qCInfo(lcCast) << "state" << state << "problem" << problem;
    m_state = state;
    m_problem = problem;
    emit changed();
}

QString TvCast::pageUrl() const
{
    if (!m_http.isListening()) {
        return {};
    }
    const QHostAddress own = ownAddressFacing(QHostAddress(m_address));
    return own.isNull() ? QString()
                        : QStringLiteral("http://%1:%2/%3/").arg(own.toString()).arg(m_http.serverPort()).arg(m_secret);
}

QHostAddress TvCast::ownAddressFacing(const QHostAddress &television) const
{
    if (television.isLoopback()) {
        return QHostAddress(QHostAddress::LocalHost);
    }
    QHostAddress fallback;
    for (const QNetworkInterface &face : QNetworkInterface::allInterfaces()) {
        if (!(face.flags() & QNetworkInterface::IsUp) || (face.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : face.addressEntries()) {
            const QHostAddress ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol) {
                continue;
            }
            if (!television.isNull() && entry.prefixLength() > 0 && television.isInSubnet(ip, entry.prefixLength())) {
                return ip;
            }
            if (fallback.isNull()) {
                fallback = ip;
            }
        }
    }
    return fallback;
}

QString TvCast::tokenFor(const QString &address) const
{
    Settings *settings = Settings::instance();
    return settings ? settings->value(QStringLiteral("tvTokens/") + address).toString() : QString();
}

// --- finding televisions ---------------------------------------------------------

void TvCast::search()
{
    m_ssdp.close();
    m_probed.clear();
    m_televisions.clear();
    if (m_ssdp.bind(QHostAddress::AnyIPv4, 0)) {
        for (const char *target : kSsdpTargets) {
            const QByteArray ask = QByteArray("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ")
                                 + target + "\r\n\r\n";
            // twice: a datagram may be lost on wi-fi
            for (int time = 0; time < 2; ++time) {
                m_ssdp.writeDatagram(ask, QHostAddress(QStringLiteral("239.255.255.250")), 1900);
            }
        }
    }
    // some wi-fi drops multicast, and a repeater may not pass it on: every
    // neighbour is asked too, so a television is found without its address
    QList<QNetworkAddressEntry> own;
    for (const QNetworkInterface &face : QNetworkInterface::allInterfaces()) {
        if ((face.flags() & QNetworkInterface::IsUp) && !(face.flags() & QNetworkInterface::IsLoopBack)) {
            own += face.addressEntries();
        }
    }
    for (const QString &address : neighbours(own)) {
        probe(address);
    }
    m_searchTimer.start();
    emit televisionsChanged();
}

QStringList TvCast::neighbours(const QList<QNetworkAddressEntry> &own)
{
    QStringList addresses;
    for (const QNetworkAddressEntry &entry : own) {
        const QHostAddress ip = entry.ip();
        // only a home network: not mobile data, not a link without a router
        if (ip.protocol() != QAbstractSocket::IPv4Protocol || !ip.isPrivateUse() || ip.isLinkLocal()) {
            continue;
        }
        // shortcut: a bigger network is only searched in the own /24, enough for home routers
        const quint32 base = ip.toIPv4Address() & 0xffffff00u;
        for (quint32 host = 1; host < 255; ++host) {
            if (base + host != ip.toIPv4Address()) {
                addresses += QHostAddress(base + host).toString();
            }
        }
    }
    addresses.removeDuplicates();
    return addresses;
}

void TvCast::readSsdp()
{
    while (m_ssdp.hasPendingDatagrams()) {
        QHostAddress from;
        QByteArray answer(int(m_ssdp.pendingDatagramSize()), Qt::Uninitialized);
        m_ssdp.readDatagram(answer.data(), answer.size(), &from);
        if (answer.toLower().contains("samsung")) {
            probe(QHostAddress(from.toIPv4Address()).toString());
        }
    }
}

void TvCast::probe(const QString &address)
{
    if (m_probed.contains(address)) {
        return;
    }
    m_probed.insert(address);
    // its name, from the same api a connection starts with
    QNetworkRequest request(QUrl(QStringLiteral("http://%1:%2/api/v2/").arg(address).arg(m_apiPort)));
    request.setTransferTimeout(3'000);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, address] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            return;
        }
        const QJsonObject device = QJsonDocument::fromJson(reply->readAll()).object().value(QLatin1StringView("device")).toObject();
        if (device.isEmpty()) {
            return;
        }
        const bool known = std::any_of(m_televisions.cbegin(), m_televisions.cend(), [&](const QVariant &entry) {
            return entry.toMap().value(QStringLiteral("address")).toString() == address;
        });
        if (!known) {
            m_televisions.append(QVariantMap {{QStringLiteral("name"), device.value(QLatin1StringView("name")).toString(address)},
                                              {QStringLiteral("address"), address}});
            emit televisionsChanged();
        }
    });
}

// --- connecting ---------------------------------------------------------------------

void TvCast::start(const QString &address)
{
    const QHostAddress host(address.trimmed());
    if (host.isNull()) {
        enter(Off, Unreachable);
        return;
    }
    if (m_state != Off) {
        stop();
    }
    m_address = host.toString();
    m_untrusted = false;
    m_certificate.clear();
    // short enough to type with a television's remote, should it not open
    // the page itself; one session on a home network does not need more
    m_secret = QString::fromLatin1(QByteArray::number(QRandomGenerator::system()->bounded(Q_UINT64_C(36) * 36 * 36 * 36 * 36 * 36 * 36 * 36), 36)
                                       .rightJustified(8, '0'));
    // the path the television's browser last had swift's page under: its tab may come back with it
    m_earlierSecret = Settings::instance() ? Settings::instance()->value(QStringLiteral("tvSecrets/") + m_address).toString() : QString();
    m_televisionName = m_address;
    m_wasAsleep = false;
    if (!listen()) {
        enter(Off, NoNetwork);
        return;
    }
    enter(Connecting);
    QNetworkRequest request(QUrl(QStringLiteral("http://%1:%2/api/v2/").arg(m_address).arg(m_apiPort)));
    request.setTransferTimeout(5'000);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, address = m_address] {
        reply->deleteLater();
        if (address != m_address || m_state != Connecting) {
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            qCWarning(lcCast) << "no television at" << address << reply->errorString();
            enter(Off, Unreachable);
            return;
        }
        readDevice(address, reply->readAll());
    });
}

void TvCast::readDevice(const QString &, const QByteArray &body)
{
    const QJsonObject top = QJsonDocument::fromJson(body).object();
    const QJsonObject device = top.value(QLatin1StringView("device")).toObject();
    // which television, and how new: newer ones may ignore ways that older ones take
    qCInfo(lcCast) << "the television is" << device.value(QLatin1StringView("modelName")).toString()
                   << device.value(QLatin1StringView("model")).toString() << device.value(QLatin1StringView("OS")).toString()
                   << "firmware" << device.value(QLatin1StringView("firmwareVersion")).toString() << "api"
                   << top.value(QLatin1StringView("version")).toString();
    m_televisionName = device.value(QLatin1StringView("name")).toString(m_address);
    m_mac = device.value(QLatin1StringView("wifiMac")).toString();
    // a television asleep still answers here, and wakes over the network
    const QString power = device.value(QLatin1StringView("PowerState")).toString();
    m_wasAsleep = !power.isEmpty() && power != QLatin1StringView("on");
    emit changed();
    if (m_wasAsleep && !m_mac.isEmpty()) {
        wake(m_mac);
    }
    connectRemote();
}

void TvCast::wake(const QString &mac)
{
    const QByteArray bytes = QByteArray::fromHex(mac.toLatin1().replace(':', "").replace('-', ""));
    if (bytes.size() != 6) {
        return;
    }
    QByteArray packet(6, char(0xff));
    for (int copy = 0; copy < 16; ++copy) {
        packet += bytes;
    }
    QUdpSocket socket;
    socket.writeDatagram(packet, QHostAddress::Broadcast, 9);
    socket.writeDatagram(packet, QHostAddress(m_address), 9);
}

void TvCast::connectRemote()
{
    QUrl url;
    url.setScheme(m_secureRemote ? QStringLiteral("wss") : QStringLiteral("ws"));
    url.setHost(m_address);
    url.setPort(m_remotePort);
    url.setPath(QStringLiteral("/api/v2/channels/samsung.remote.control"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("name"), QString::fromLatin1(deviceName().toUtf8().toBase64()));
    const QString token = tokenFor(m_address);
    if (!token.isEmpty()) {
        query.addQueryItem(QStringLiteral("token"), token);
    }
    url.setQuery(query);
    m_remote.abort();
    m_remote.open(url);
}

void TvCast::remoteMessage(const QString &message)
{
    const QJsonObject object = QJsonDocument::fromJson(message.toUtf8()).object();
    const QString event = object.value(QLatin1StringView("event")).toString();
    qCInfo(lcCast) << "television says" << event;
    if (event == QLatin1StringView("ms.channel.connect")) {
        m_askTimer.stop();
        const QString token = object.value(QLatin1StringView("data")).toObject().value(QLatin1StringView("token")).toString();
        if (!token.isEmpty()) {
            if (Settings *settings = Settings::instance()) {
                settings->setValue(QStringLiteral("tvTokens/") + m_address, token);
            }
        }
        if (!m_certificate.isEmpty()) {
            if (Settings *settings = Settings::instance()) {
                settings->setValue(QStringLiteral("tvCertificates/") + m_address, m_certificate);
            }
        }
        if (m_wasAsleep) {
            // asleep, the power key wakes it; awake, it would put it to sleep
            pressKey("KEY_POWER");
            enter(Opening);
            pollUntilOn(20);
            return;
        }
        openPage();
    } else if (event == QLatin1StringView("ms.remote.imeStart")) {
        // the television's keyboard came up, on its browser's address bar:
        // swift types the page's address there
        qCInfo(lcCast) << "television says" << message.left(400);
        m_keyboardSeen = true;
        if (m_state == Opening && !m_pageAsked && m_typed < 3) {
            typeAddress();
        }
    } else if (event == QLatin1StringView("ms.remote.touchEnable")) {
        // a browser came to the front: if its keyboard does not come by
        // itself, swift clicks its address bar
        qCInfo(lcCast) << "television says" << message.left(400);
        clickAddressBarSoon();
    } else if (event == QLatin1StringView("ms.channel.unauthorized")) {
        m_remote.abort();
        enter(Off, Refused);
    } else if (event == QLatin1StringView("ms.channel.timeOut")) {
        // nobody answered the question on screen: a television that did not
        // wake has its screen off, and asks in the dark
        m_remote.abort();
        enter(Off, m_wasAsleep ? Asleep : Refused);
    } else {
        qCInfo(lcCast) << "television says" << message.left(400);
    }
}

void TvCast::pollUntilOn(int triesLeft)
{
    QNetworkRequest request(QUrl(QStringLiteral("http://%1:%2/api/v2/").arg(m_address).arg(m_apiPort)));
    request.setTransferTimeout(2'000);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, triesLeft, address = m_address] {
        reply->deleteLater();
        if (address != m_address || m_state != Opening) {
            return;
        }
        const QJsonObject device = QJsonDocument::fromJson(reply->readAll()).object().value(QLatin1StringView("device")).toObject();
        if (device.value(QLatin1StringView("PowerState")).toString() == QLatin1StringView("on") || triesLeft <= 0) {
            // a moment more for its home screen, which would cover the browser
            QTimer::singleShot(2'500, this, [this, address] {
                if (address == m_address && m_state == Opening) {
                    openPage();
                }
            });
            return;
        }
        QTimer::singleShot(1'000, this, [this, triesLeft, address] {
            if (address == m_address && m_state == Opening) {
                pollUntilOn(triesLeft - 1);
            }
        });
    });
}

void TvCast::openPage(int attempt)
{
    const QString url = pageUrl();
    // the browser, opened at the page: as samsung's own apps do it. newer
    // televisions have another browser ("samsung internet", an app of its
    // own number), tried when the first did not come for the page
    struct Way {
        const char *app;
        const char *action;
    };
    static constexpr Way kWays[] = {{"org.tizen.browser", "NATIVE_LAUNCH"},
                                    {"3201907018807", "NATIVE_LAUNCH"},
                                    {"3201907018807", "DEEP_LINK"}};
    const Way way = kWays[attempt];
    const QJsonObject launch {{"method", "ms.channel.emit"},
                              {"params", QJsonObject {{"event", "ed.apps.launch"}, {"to", "host"},
                                                      {"data", QJsonObject {{"appId", way.app},
                                                                            {"action_type", way.action},
                                                                            {"metaTag", url}}}}}};
    m_remote.sendTextMessage(QString::fromUtf8(QJsonDocument(launch).toJson(QJsonDocument::Compact)));
    qCInfo(lcCast) << "asked the television to open" << url << "with" << way.app << way.action;
    if (attempt == 0) {
        m_pageAsked = false;
        m_keyboardSeen = false;
        m_walked = 0;
        m_typed = 0;
        if (m_pages.isEmpty()) {
            enter(Opening);
            m_openTimer.start();
        }
        // a television that ignored all the ways before gets its browser at once
        Settings *settings = Settings::instance();
        if (settings && settings->value(QStringLiteral("tvPlainBrowser/") + m_address).toBool()) {
            qCInfo(lcCast) << "this television ignores the ways: its browser is opened at once";
            launchBrowserPlainly();
            return;
        }
    }
    if (attempt + 1 == int(std::size(kWays))) {
        // the last way: the device api opens the browser at no page, and
        // swift types the address once its keyboard is up
        QTimer::singleShot(kNextWayMs, this, [this, address = m_address] {
            if (address == m_address && m_state == Opening && !m_pageAsked && m_pages.isEmpty()) {
                launchBrowserPlainly();
            }
        });
    }
    if (attempt + 1 < int(std::size(kWays))) {
        QTimer::singleShot(kNextWayMs, this, [this, attempt, address = m_address] {
            if (address == m_address && m_state == Opening && !m_pageAsked && m_pages.isEmpty()) {
                openPage(attempt + 1);
            }
        });
    }
}

void TvCast::clickAddressBarSoon()
{
    // samsung's browser is worked with a pointer, not with the arrow keys:
    // the pointer goes to the top left corner, then onto the address bar
    if (m_state != Opening || m_pageAsked || m_keyboardSeen || m_walked >= 2) {
        return;
    }
    ++m_walked;
    QTimer::singleShot(3'000, this, [this, address = m_address] {
        if (address != m_address || m_state != Opening || m_pageAsked || m_keyboardSeen) {
            return;
        }
        qCInfo(lcCast) << "clicking the browser's address bar";
        const auto mouse = [this](const QJsonObject &params) {
            const QJsonObject message {{"method", "ms.remote.control"}, {"params", params}};
            m_remote.sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
        };
        const auto move = [&mouse](int x, int y) {
            mouse({{"Cmd", "Move"}, {"Position", QJsonObject {{"x", x}, {"y", y}, {"Time", "0"}}},
                   {"TypeOfRemote", "ProcessMouseDevice"}});
        };
        for (int i = 0; i < 6; ++i) {
            move(-500, -500);
        }
        // shortcut: where the address bar of a 2020 samsung's browser sits, guessed; measure it on more televisions
        move(700, 45);
        mouse({{"Cmd", "LeftClick"}, {"TypeOfRemote", "ProcessMouseDevice"}});
    });
}

void TvCast::pressKey(const char *key)
{
    const QJsonObject press {{"method", "ms.remote.control"},
                             {"params", QJsonObject {{"Cmd", "Click"}, {"DataOfCmd", key},
                                                     {"Option", "false"}, {"TypeOfRemote", "SendRemoteKey"}}}};
    m_remote.sendTextMessage(QString::fromUtf8(QJsonDocument(press).toJson(QJsonDocument::Compact)));
}

void TvCast::typeAddress()
{
    ++m_typed;
    const QJsonObject text {{"method", "ms.remote.control"},
                            {"params", QJsonObject {{"Cmd", QString::fromLatin1(pageUrl().toUtf8().toBase64())},
                                                    {"DataOfCmd", "base64"}, {"TypeOfRemote", "SendInputString"}}}};
    const QJsonObject done {{"method", "ms.remote.control"}, {"params", QJsonObject {{"TypeOfRemote", "SendInputEnd"}}}};
    m_remote.sendTextMessage(QString::fromUtf8(QJsonDocument(text).toJson(QJsonDocument::Compact)));
    m_remote.sendTextMessage(QString::fromUtf8(QJsonDocument(done).toJson(QJsonDocument::Compact)));
    qCInfo(lcCast) << "typed the address into the television";
    // a browser that only closed its keyboard is sent on with enter
    QTimer::singleShot(1'500, this, [this, address = m_address] {
        if (address == m_address && m_state == Opening && !m_pageAsked) {
            pressKey("KEY_ENTER");
        }
    });
}

void TvCast::launchBrowserPlainly(int attempt)
{
    // the remote channel's ways were ignored: the device api opens an app,
    // though at no page, so the person only has to type the address there
    static constexpr const char *kBrowsers[] = {"org.tizen.browser", "3201907018807"};
    if (Settings *settings = Settings::instance(); settings && attempt == 0) {
        settings->setValue(QStringLiteral("tvPlainBrowser/") + m_address, true);
    }
    const QString app = QString::fromLatin1(kBrowsers[attempt]);
    QNetworkRequest request(QUrl(QStringLiteral("http://%1:%2/api/v2/applications/%3").arg(m_address).arg(m_apiPort).arg(app)));
    // a television may open it and still not answer in time
    request.setTransferTimeout(10'000);
    QNetworkReply *reply = m_network.post(request, QByteArray());
    connect(reply, &QNetworkReply::finished, this, [this, reply, app, attempt, address = m_address] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        qCInfo(lcCast) << "opened" << app << "through the device api:" << status << reply->errorString()
                       << reply->readAll().left(200);
        if (status >= 300 && attempt + 1 < int(std::size(kBrowsers)) && address == m_address
            && m_state == Opening) {
            launchBrowserPlainly(attempt + 1);
        } else if (address == m_address) {
            // a browser already in front does not say so again
            clickAddressBarSoon();
        }
    });
}

void TvCast::trustAgain()
{
    const QString address = m_address;
    if (Settings *settings = Settings::instance()) {
        settings->setValue(QStringLiteral("tvCertificates/") + address, QString());
        settings->setValue(QStringLiteral("tvTokens/") + address, QString());
    }
    start(address);
}

void TvCast::stop()
{
    m_askTimer.stop();
    m_openTimer.stop();
    m_remote.abort();
    m_remoteOpen = false;
    const QJsonObject bye {{"type", "bye"}};
    for (QWebSocket *page : std::exchange(m_pages, {})) {
        page->disconnect(this);
        page->sendTextMessage(QString::fromUtf8(QJsonDocument(bye).toJson(QJsonDocument::Compact)));
        page->close();
        page->deleteLater();
    }
    m_pump.stop();
    if (m_enable) {
        m_enable(false);
    }
    m_http.close();
    m_address.clear();
    m_televisionName.clear();
    emit listenersChanged();
    enter(Off);
}

// --- the page and the sound ---------------------------------------------------------

bool TvCast::listen()
{
    if (m_http.isListening()) {
        return true;
    }
    return m_http.listen(QHostAddress::AnyIPv4, kPagePort) || m_http.listen(QHostAddress::AnyIPv4, 0);
}

void TvCast::serve(QTcpSocket *socket)
{
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
        const QByteArray head = socket->peek(16'384);
        const qsizetype end = head.indexOf("\r\n\r\n");
        if (end < 0) {
            if (head.size() >= 16'384) {
                socket->abort();
            }
            return;
        }
        const QList<QByteArray> request = head.left(head.indexOf("\r\n")).split(' ');
        qCInfo(lcCast) << "asked by" << socket->peerAddress().toString() << request.value(0) << request.value(1).left(40);
        // anything else on the wi-fi is shown nothing: only the address the
        // television was given leads in
        const QByteArray prefix = '/' + m_secret.toLatin1() + '/';
        const QByteArray full = request.value(1).split('?').value(0);
        QByteArray path = !m_secret.isEmpty() && full.startsWith(prefix) ? '/' + full.mid(prefix.size()) : QByteArray();
        const bool fromTelevision = QHostAddress(m_address).isEqual(socket->peerAddress(), QHostAddress::ConvertV4MappedToIPv4);
        if (path == "/ws" && fromTelevision) {
            if (Settings *settings = Settings::instance();
                settings && settings->value(QStringLiteral("tvSecrets/") + m_address).toString() != m_secret) {
                settings->setValue(QStringLiteral("tvSecrets/") + m_address, m_secret);
            }
        }
        // a television's browser brings back its last tab, swift's page of the
        // time before under that time's path: from the television itself, it leads in too
        const QByteArray earlier = '/' + m_earlierSecret.toLatin1() + '/';
        if (path.isEmpty() && !m_earlierSecret.isEmpty() && fromTelevision && full.startsWith(earlier)) {
            path = '/' + full.mid(earlier.size());
        }
        // a guess from elsewhere is no page: swift keeps on bringing the real one
        if (!path.isEmpty()) {
            m_pageAsked = true;
        }
        if (head.toLower().contains("upgrade: websocket") && path == "/ws") {
            // the websocket server reads the handshake itself
            socket->disconnect(this);
            disconnect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            m_pageServer.handleConnection(socket);
            return;
        }
        socket->read(end + 4);
        if (request.value(0) != "GET") {
            socket->write(response(404, "text/plain", "no"));
        } else if (!m_secret.isEmpty() && full == prefix.chopped(1)) {
            // some televisions' browsers drop the last slash: the page's
            // own paths are relative to it, so it is put back
            socket->write("HTTP/1.1 302 Found\r\nLocation: " + prefix
                          + "\r\nContent-Length: 0\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n");
        } else if (path == "/" || path == "/index.html") {
            QFile page(QStringLiteral(":/qt/qml/Swift/resources/tv/index.html"));
            socket->write(page.open(QIODevice::ReadOnly) ? response(200, "text/html; charset=utf-8", page.readAll())
                                                         : response(404, "text/plain", "no page"));
        } else if (path == "/art") {
            QFile art(m_artFile);
            const QByteArray bytes = !m_artBytes.isEmpty() ? m_artBytes
                : !m_artFile.isEmpty() && art.open(QIODevice::ReadOnly) ? art.read(16 * 1024 * 1024) : QByteArray();
            if (!bytes.isEmpty()) {
                socket->write(response(200, bytes.startsWith("\x89PNG") ? "image/png"
                                            : bytes.startsWith("RIFF")  ? "image/webp" : "image/jpeg", bytes));
            } else {
                socket->write(response(404, "text/plain", "no cover"));
            }
        } else if (path == "/font.ttf") {
            QFile font(fontPath());
            if (font.open(QIODevice::ReadOnly)) {
                socket->write(response(200, "font/ttf", font.readAll()));
            } else {
                socket->write(response(404, "text/plain", "no font"));
            }
        } else {
            socket->write(response(404, "text/plain", "no such page"));
        }
        socket->disconnectFromHost();
    });
}

void TvCast::addPage(QWebSocket *page)
{
    m_pages.append(page);
    connect(page, &QWebSocket::textMessageReceived, this, [this](const QString &text) {
        const QJsonObject message = QJsonDocument::fromJson(text.toUtf8()).object();
        if (message.value(QLatin1StringView("type")).toString() != QLatin1StringView("command")) {
            return;
        }
        const QString command = message.value(QLatin1StringView("command")).toString();
        qCInfo(lcCast) << "the television's page says" << command;
        if (command == QLatin1StringView("toggle") || command == QLatin1StringView("next")
            || command == QLatin1StringView("previous")) {
            emit commandReceived(command);
        }
    });
    connect(page, &QWebSocket::disconnected, this, [this, page] {
        m_pages.removeAll(page);
        page->deleteLater();
        emit listenersChanged();
        if (m_pages.isEmpty()) {
            // the television closed its page: the phone plays again
            m_pump.stop();
            if (m_enable) {
                m_enable(false);
            }
            if (m_state == Streaming) {
                enter(Opening, NotOpened);
            }
        }
    });
    // before any sound the rate is not known yet: the page assumes 48 khz
    // until pump() tells it otherwise
    const int rate = m_rate();
    m_sentRate = rate;
    page->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject {{"type", "hello"}, {"rate", rate > 0 ? rate : 48'000}})
                                                .toJson(QJsonDocument::Compact)));
    if (!m_song.isEmpty()) {
        page->sendTextMessage(QString::fromUtf8(QJsonDocument(m_song).toJson(QJsonDocument::Compact)));
    }
    if (!m_playState.isEmpty()) {
        page->sendTextMessage(QString::fromUtf8(QJsonDocument(m_playState).toJson(QJsonDocument::Compact)));
    }
    if (m_pages.size() == 1) {
        if (m_enable) {
            m_enable(true);
        }
        m_pump.start();
    }
    m_openTimer.stop();
    emit listenersChanged();
    enter(Streaming);
}

void TvCast::pump()
{
    const int rate = m_rate();
    if (rate > 0 && rate != m_sentRate) {
        m_sentRate = rate;
        sendToPages(QJsonObject {{"type", "hello"}, {"rate", rate}});
    }
    for (;;) {
        const qsizetype count = m_read(m_floats.data(), m_floats.size());
        if (count <= 0) {
            return;
        }
        QByteArray block(count * qsizetype(sizeof(qint16)), Qt::Uninitialized);
        auto *out = reinterpret_cast<qint16 *>(block.data());
        for (qsizetype index = 0; index < count; ++index) {
            out[index] = qint16(std::lround(std::clamp(m_floats.at(index), -1.0f, 1.0f) * 32767.0f));
        }
        for (QWebSocket *page : std::as_const(m_pages)) {
            page->sendBinaryMessage(block);
        }
        if (count < m_floats.size()) {
            return;
        }
    }
}

void TvCast::sendToPages(const QJsonObject &message)
{
    const QString text = QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact));
    for (QWebSocket *page : std::as_const(m_pages)) {
        page->sendTextMessage(text);
    }
}

void TvCast::publishSong(const QVariantMap &song)
{
    QJsonObject object = QJsonObject::fromVariantMap(song);
    object.insert(QStringLiteral("type"), QStringLiteral("song"));
    // the television gets every cover from here, beside the page: one from
    // the web the phone fetches first, as the television may not reach its
    // server (behind a vpn) nor should see a key in its address. anything
    // else (a picture made in the app) it goes without
    const QUrl art(object.value(QLatin1StringView("art")).toString());
    const int count = ++m_artCount;
    m_artFile = art.isLocalFile() ? art.toLocalFile() : QString();
    m_artBytes.clear();
    object.insert(QStringLiteral("art"), m_artFile.isEmpty() ? QString() : QStringLiteral("art?%1").arg(count));
    if (art.scheme() == QLatin1StringView("http") || art.scheme() == QLatin1StringView("https")) {
        QNetworkRequest request(art);
        request.setTransferTimeout(15'000);
        QNetworkReply *reply = m_network.get(request);
        connect(reply, &QNetworkReply::finished, this, [this, reply, count] {
            reply->deleteLater();
            const QByteArray bytes = reply->read(16 * 1024 * 1024);
            if (count != m_artCount) {
                return;
            }
            if (reply->error() != QNetworkReply::NoError || bytes.isEmpty()) {
                qCWarning(lcCast) << "no cover for the television:" << reply->errorString();
                return;
            }
            m_artBytes = bytes;
            m_song.insert(QStringLiteral("art"), QStringLiteral("art?%1").arg(count));
            sendToPages(m_song);
        });
    }
    m_song = object;
    qCInfo(lcCast) << "now playing" << object.value(QLatin1StringView("title")).toString() << "to" << m_pages.size() << "pages";
    sendToPages(m_song);
}

void TvCast::publishState(bool playing, double positionMs, double durationMs)
{
    m_playState = QJsonObject {{"type", "state"}, {"playing", playing}, {"positionMs", positionMs}, {"durationMs", durationMs}};
    sendToPages(m_playState);
}

} // namespace swift
