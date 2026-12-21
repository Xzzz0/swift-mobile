#include "jam/WifiJam.h"

#include "cast/TvCast.h"
#include "core/Async.h"
#include "jam/JamSession.h"
#include "jellyfin/JellyfinClient.h"
#include "library/LibraryStore.h"
#include "playback/PlaybackController.h"
#include "spotify/SpotifySession.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QUuid>

#include <algorithm>

Q_LOGGING_CATEGORY(lcWifiJam, "swift.wifijam")

namespace swift {

namespace {

WifiJam *s_instance = nullptr;

/// the clock is sent this often, so a phone that drifted is set right
constexpr int kHeartbeatMs = 3'000;
/// a player this far off the jam's clock is moved to it
constexpr qint64 kDriftMs = 2'500;
constexpr int kMaxQueue = 500;
constexpr int kMaxMembers = 32;
constexpr qint64 kMaxMessage = 256 * 1024;
/// who added a song in spotify's own app, through the bridge
constexpr auto kSpotifyApp = QLatin1StringView("spotify-app");

QString compact(const QJsonObject &object)
{
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QString clipped(QString text, int length)
{
    text = text.simplified();
    return text.size() > length ? text.left(length) : text;
}

/// a title or a name as it can be compared across sources: no "(feat. …)",
/// "[live]" or "- remastered 2011", no case, no punctuation
QString normalized(QString text)
{
    static const QRegularExpression brackets(QStringLiteral("[\\(\\[][^\\)\\]]*[\\)\\]]"));
    static const QRegularExpression suffix(QStringLiteral("\\s+-\\s+.*$"));
    static const QRegularExpression featuring(QStringLiteral("\\b(feat\\.?|ft\\.?|featuring)\\s.*$"));
    static const QRegularExpression other(QStringLiteral("[^\\p{L}\\p{N}]+"));
    text = text.toLower();
    text.remove(brackets);
    text.remove(suffix);
    text.remove(featuring);
    text.replace(other, QStringLiteral(" "));
    return text.simplified();
}

QStringList artistNames(const Song &song)
{
    QStringList names;
    for (const Artist &artist : song.artistItems) {
        names += normalized(artist.name);
    }
    if (names.isEmpty()) {
        for (const QString &name : song.artists.split(QLatin1Char(','))) {
            names += normalized(name);
        }
    }
    names.removeAll(QString());
    return names;
}

/// a song from a guest, kept to what the jam needs and can trust
Song songFrom(const QJsonObject &object)
{
    Song song;
    song.name = clipped(object.value(QLatin1StringView("name")).toString(), 200);
    song.artists = clipped(object.value(QLatin1StringView("artists")).toString(), 300);
    song.albumName = clipped(object.value(QLatin1StringView("album")).toString(), 200);
    const QUrl art(object.value(QLatin1StringView("art")).toString());
    if (art.scheme() == QLatin1StringView("https") || art.scheme() == QLatin1StringView("http")) {
        song.artworkUrl = art;
    }
    // only the shapes swift plays itself: nothing that reaches into files
    static const QRegularExpression playable(QStringLiteral("^(spotify:track:[A-Za-z0-9]{22}|jellyfin:track:[A-Za-z0-9-]{1,64})$"));
    const QString uri = object.value(QLatin1StringView("uri")).toString();
    song.uri = playable.match(uri).hasMatch() ? uri : QString();
    song.durationMs = std::clamp(object.value(QLatin1StringView("durationMs")).toInt(), 0, 3 * 3600 * 1000);
    return song;
}

QJsonObject songJson(const Song &song)
{
    return {{"name", song.name},
            {"artists", song.artists},
            {"album", song.albumName},
            {"art", song.artworkUrl.toString()},
            {"uri", song.uri},
            {"durationMs", song.durationMs}};
}

} // namespace

WifiJam::WifiJam(SpotifySession *session, PlaybackController *player, QObject *parent)
    : QObject(parent)
    , m_session(session)
    , m_player(player)
    , m_ownId(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    if (!s_instance) {
        s_instance = this;
    }
    m_clock.start();
    m_end.setSingleShot(true);
    connect(&m_end, &QTimer::timeout, this, &WifiJam::advance);
    m_heartbeat.setInterval(kHeartbeatMs);
    connect(&m_heartbeat, &QTimer::timeout, this, &WifiJam::broadcast);
    m_followTimer.setInterval(1'000);
    connect(&m_followTimer, &QTimer::timeout, this, &WifiJam::follow);

    connect(&m_http, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket *socket = m_http.nextPendingConnection()) {
            serve(socket);
        }
    });
    connect(&m_server, &QWebSocketServer::newConnection, this, [this] {
        while (QWebSocket *socket = m_server.nextPendingConnection()) {
            welcome(socket);
        }
    });

    m_host.setMaxAllowedIncomingMessageSize(kMaxMessage);
    connect(&m_host, &QWebSocket::connected, this, [this] {
        m_host.sendTextMessage(compact({{"t", "hello"}, {"id", m_ownId}, {"name", ownName()}, {"service", ownService()}}));
    });
    connect(&m_host, &QWebSocket::textMessageReceived, this, &WifiJam::hostMessage);
    connect(&m_host, &QWebSocket::disconnected, this, [this] {
        if (m_state == Joining || m_state == Joined) {
            const bool wasIn = m_state == Joined;
            stopAll();
            enter(Off, m_leaving ? NoProblem : wasIn ? Ended : Unreachable);
        }
    });

    m_searchTimer.setSingleShot(true);
    m_searchTimer.setInterval(6'000);
    connect(&m_searchTimer, &QTimer::timeout, this, &WifiJam::foundChanged);

    // the person's own transport, while the own player follows the jam
    m_player->setSteering([this](const QString &action, int positionMs) { return steer(action, positionMs); });
}

WifiJam::~WifiJam()
{
    m_player->setSteering({});
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

WifiJam *WifiJam::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

WifiJam *WifiJam::instance()
{
    return s_instance;
}

void WifiJam::enter(State state, Problem problem)
{
    qCInfo(lcWifiJam) << "state" << state << "problem" << problem;
    m_state = state;
    m_problem = problem;
    emit changed();
}

QString WifiJam::ownName() const
{
    if (m_session->usesJellyfin() && m_session->jellyfin()) {
        const QString name = m_session->jellyfin()->userName();
        if (!name.isEmpty()) {
            return name;
        }
    }
    LibraryStore *library = LibraryStore::instance();
    const QString name = library ? library->profileName() : QString();
    return name.isEmpty() ? QStringLiteral("Swift") : name;
}

QString WifiJam::ownService() const
{
    return m_session->usesJellyfin() ? QStringLiteral("jellyfin") : QStringLiteral("spotify");
}

QString WifiJam::ownServer() const
{
    return m_session->usesJellyfin() && m_session->jellyfin() ? m_session->jellyfin()->server() : QString();
}

QPair<bool, bool> WifiJam::rights(const QString &memberId) const
{
    if (m_state == Off || m_state == Joining) {
        return {false, false};
    }
    for (const Member &member : m_members) {
        if (member.id == memberId) {
            return {member.canAdd, member.canControl};
        }
    }
    return {false, false};
}

QVariantList WifiJam::members() const
{
    QVariantList list;
    for (const Member &member : m_members + spotifyAppMembers()) {
        list.append(QVariantMap {{QStringLiteral("id"), member.id},
                                 {QStringLiteral("name"), member.name},
                                 {QStringLiteral("service"), member.service},
                                 {QStringLiteral("isHost"), member.id == m_members.first().id},
                                 {QStringLiteral("isMe"), member.id == m_ownId},
                                 {QStringLiteral("canAdd"), member.canAdd},
                                 {QStringLiteral("canControl"), member.canControl}});
    }
    return list;
}

QVariantList WifiJam::queue() const
{
    QVariantList list;
    QString byName;
    for (int index = std::max(m_index, 0); index < m_queue.size(); ++index) {
        const Entry &entry = m_queue.at(index);
        byName = entry.by == kSpotifyApp ? tr("Spotify") : QString();
        for (const Member &member : m_members) {
            if (member.id == entry.by) {
                byName = member.name;
            }
        }
        list.append(QVariantMap {{QStringLiteral("name"), entry.song.name},
                                 {QStringLiteral("artists"), entry.song.artists},
                                 {QStringLiteral("artworkUrl"), entry.song.artworkUrl},
                                 {QStringLiteral("by"), byName},
                                 {QStringLiteral("current"), index == m_index}});
    }
    return list;
}

bool WifiJam::isMissing() const
{
    if (m_index < 0 || m_index >= m_queue.size()) {
        return false;
    }
    const QString key = m_queue.at(m_index).key;
    return m_resolved.contains(key) && !m_resolved.value(key).isValid();
}

void WifiJam::setGuestsAdd(bool on)
{
    m_guestsAdd = on;
    for (int index = 1; index < m_members.size(); ++index) {
        m_members[index].canAdd = on;
    }
    broadcast();
}

void WifiJam::setGuestsControl(bool on)
{
    m_guestsControl = on;
    for (int index = 1; index < m_members.size(); ++index) {
        m_members[index].canControl = on;
    }
    broadcast();
}

void WifiJam::setRights(const QString &memberId, bool canAdd, bool canControl)
{
    if (m_state != Hosting) {
        return;
    }
    // the host keeps both
    for (int index = 1; index < m_members.size(); ++index) {
        if (m_members[index].id == memberId) {
            m_members[index].canAdd = canAdd;
            m_members[index].canControl = canControl;
        }
    }
    broadcast();
}

// --- finding jams ---------------------------------------------------------------

void WifiJam::search()
{
    m_found.clear();
    m_probed.clear();
    // asked one by one, as televisions are: wi-fi often drops broadcasts
    QList<QNetworkAddressEntry> own;
    for (const QNetworkInterface &face : QNetworkInterface::allInterfaces()) {
        if ((face.flags() & QNetworkInterface::IsUp) && !(face.flags() & QNetworkInterface::IsLoopBack)) {
            own += face.addressEntries();
        }
    }
    for (const QString &address : TvCast::neighbours(own)) {
        probe(address);
    }
    m_searchTimer.start();
    emit foundChanged();
}

void WifiJam::probe(const QString &address, quint16 port)
{
    const QString key = address + QLatin1Char(':') + QString::number(port);
    if (m_probed.contains(key)) {
        return;
    }
    m_probed.insert(key);
    QNetworkRequest request(QUrl(QStringLiteral("http://%1:%2/jam").arg(address).arg(port)));
    request.setTransferTimeout(2'500);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, address, port] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            return;
        }
        const QJsonObject jam = QJsonDocument::fromJson(reply->read(16'384)).object();
        if (jam.value(QLatin1StringView("swiftJam")).toInt() != 1) {
            return;
        }
        m_found.append(QVariantMap {{QStringLiteral("name"), clipped(jam.value(QLatin1StringView("name")).toString(), 60)},
                                    {QStringLiteral("address"), address},
                                    {QStringLiteral("port"), port},
                                    {QStringLiteral("members"), jam.value(QLatin1StringView("members")).toInt()},
                                    {QStringLiteral("everyoneHears"), jam.value(QLatin1StringView("everyone")).toBool()}});
        emit foundChanged();
    });
}

// --- hosting --------------------------------------------------------------------

void WifiJam::host(bool everyoneHears)
{
    if (m_state != Off) {
        leave();
    }
    if (!m_http.listen(QHostAddress::AnyIPv4, kPort) && !m_http.listen(QHostAddress::AnyIPv4, 0)) {
        enter(Off, NoNetwork);
        return;
    }
    m_everyone = everyoneHears;
    m_jamName = tr("%1's Jam").arg(ownName());
    m_members = {Member {m_ownId, ownName(), ownService(), true, true, nullptr}};
    m_queue.clear();
    m_resolved.clear();
    m_index = -1;
    m_applied.clear();
    m_playing = false;
    // it starts with what plays now, where it is
    if (m_player->hasSong() && !m_player->currentSong().isLocalFile()) {
        const Song current = m_player->currentSong();
        addEntry(current, ownService(), ownServer(), m_ownId);
        m_resolved.insert(m_queue.first().key, current);
        m_applied = m_queue.first().key;
        m_index = 0;
        setClock(m_player->isPlaying(), m_player->livePositionMs());
    }
    m_heartbeat.start();
    m_followTimer.start();
    enter(Hosting);
    broadcast();
}

void WifiJam::serve(QTcpSocket *socket)
{
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
        const QByteArray head = socket->peek(8'192);
        const qsizetype end = head.indexOf("\r\n\r\n");
        if (end < 0) {
            if (head.size() >= 8'192) {
                socket->abort();
            }
            return;
        }
        const QList<QByteArray> request = head.left(head.indexOf("\r\n")).split(' ');
        const QByteArray path = request.value(1).split('?').value(0);
        // a web page in a browser always says where it comes from; swift
        // itself does not: so no page on the wi-fi steers a jam
        const bool fromBrowser = head.toLower().contains("\r\norigin:");
        if (head.toLower().contains("upgrade: websocket") && path == "/ws" && !fromBrowser) {
            socket->disconnect(this);
            disconnect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            m_server.handleConnection(socket);
            return;
        }
        socket->read(end + 4);
        QByteArray body = "no";
        QByteArray status = "404 Not Found";
        if (request.value(0) == "GET" && path == "/jam" && m_state == Hosting) {
            body = QJsonDocument(QJsonObject {{"swiftJam", 1},
                                              {"name", m_jamName},
                                              {"members", int(m_members.size())},
                                              {"everyone", m_everyone}})
                       .toJson(QJsonDocument::Compact);
            status = "200 OK";
        }
        socket->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: "
                      + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
    });
}

void WifiJam::welcome(QWebSocket *socket)
{
    // those still to say hello count too, and get a few seconds to
    const auto open = findChildren<QWebSocket *>(Qt::FindDirectChildrenOnly).size();
    if (m_state != Hosting || open >= kMaxMembers) {
        socket->close();
        socket->deleteLater();
        return;
    }
    socket->setParent(this);
    QTimer::singleShot(5'000, socket, [this, socket] {
        if (std::none_of(m_members.cbegin(), m_members.cend(), [&](const Member &m) { return m.socket == socket; })) {
            socket->abort();
        }
    });
    socket->setMaxAllowedIncomingMessageSize(kMaxMessage);
    connect(socket, &QWebSocket::textMessageReceived, this,
            [this, socket](const QString &text) { guestMessage(socket, text); });
    connect(socket, &QWebSocket::disconnected, this, [this, socket] {
        m_members.removeIf([&](const Member &member) { return member.socket == socket; });
        socket->deleteLater();
        broadcast();
    });
}

void WifiJam::guestMessage(QWebSocket *socket, const QString &text)
{
    const QJsonObject message = QJsonDocument::fromJson(text.toUtf8()).object();
    const QString type = message.value(QLatin1StringView("t")).toString();
    const auto member = std::find_if(m_members.begin(), m_members.end(), [&](const Member &m) { return m.socket == socket; });
    if (type == QLatin1StringView("hello")) {
        if (member != m_members.end() || m_members.size() >= kMaxMembers) {
            return;
        }
        QString id = clipped(message.value(QLatin1StringView("id")).toString(), 64);
        // one id, one member: a guest cannot pass for another, or the host
        const bool taken = id.isEmpty()
                        || std::any_of(m_members.cbegin(), m_members.cend(), [&](const Member &m) { return m.id == id; });
        if (taken) {
            id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }
        const QString service = message.value(QLatin1StringView("service")).toString() == QLatin1StringView("jellyfin")
                                  ? QStringLiteral("jellyfin")
                                  : QStringLiteral("spotify");
        QString name = clipped(message.value(QLatin1StringView("name")).toString(), 40);
        m_members.append(Member {id, name.isEmpty() ? tr("Guest") : name, service, m_guestsAdd, m_guestsControl, socket});
        // its own id, so it knows which of the members it is
        socket->sendTextMessage(compact({{"t", "you"}, {"id", id}}));
        broadcast();
        return;
    }
    if (member == m_members.end()) {
        return;
    }
    if (type == QLatin1StringView("add") && member->canAdd) {
        const QJsonObject song = message.value(QLatin1StringView("song")).toObject();
        const QString service = message.value(QLatin1StringView("service")).toString() == QLatin1StringView("jellyfin")
                                  ? QStringLiteral("jellyfin")
                                  : QStringLiteral("spotify");
        addEntry(songFrom(song), service, clipped(message.value(QLatin1StringView("server")).toString(), 300), member->id);
    } else if (type == QLatin1StringView("control") && member->canControl) {
        apply(member->id, message.value(QLatin1StringView("action")).toString(),
              message.value(QLatin1StringView("pos")).toInt());
    }
}

void WifiJam::addEntry(const Song &song, const QString &service, const QString &server, const QString &by)
{
    if (song.name.isEmpty() || m_queue.size() >= kMaxQueue) {
        return;
    }
    m_queue.append(Entry {QUuid::createUuid().toString(QUuid::Id128), song, service, server, by});
    // the queue had run out: the new song plays at once
    if (m_index < 0 || (m_index == m_queue.size() - 2 && !m_playing && position() >= m_queue.at(m_index).song.durationMs
                        && m_queue.at(m_index).song.durationMs > 0)) {
        m_index = int(m_queue.size()) - 1;
        setClock(true, 0);
    }
    broadcast();
}

void WifiJam::apply(const QString &, const QString &action, int positionMs)
{
    if (m_index < 0) {
        return;
    }
    if (action == QLatin1StringView("toggle")) {
        setClock(!m_playing, position());
    } else if (action == QLatin1StringView("next")) {
        advance();
        return;
    } else if (action == QLatin1StringView("previous")) {
        if (position() > 3'000 || m_index == 0) {
            setClock(m_playing, 0);
        } else {
            --m_index;
            setClock(true, 0);
        }
    } else if (action == QLatin1StringView("seek")) {
        setClock(m_playing, std::max(positionMs, 0));
    } else {
        return;
    }
    broadcast();
}

void WifiJam::advance()
{
    if (m_index + 1 < m_queue.size()) {
        ++m_index;
        setClock(true, 0);
    } else if (m_index >= 0) {
        // the end of the queue: it waits for the next song added
        setClock(false, m_queue.at(m_index).song.durationMs);
    }
    broadcast();
}

void WifiJam::setClock(bool playing, qint64 positionMs)
{
    m_playing = playing;
    m_basePosition = positionMs;
    ++m_clockRev;
    m_since = m_clock.elapsed();
    m_end.stop();
    if (m_state == Hosting || m_state == Off) {
        const int duration = m_index >= 0 && m_index < m_queue.size() ? m_queue.at(m_index).song.durationMs : 0;
        // the song as its source knows it decides the jam's time; another
        // source's version may be a little longer or shorter
        if (playing && duration > 0) {
            m_end.start(int(std::max<qint64>(duration - positionMs, 0)));
        }
    }
}

qint64 WifiJam::position() const
{
    return m_basePosition + (m_playing ? m_clock.elapsed() - m_since : 0);
}

QJsonObject WifiJam::stateMessage() const
{
    QJsonArray members;
    for (const Member &member : m_members + spotifyAppMembers()) {
        members.append(QJsonObject {{"id", member.id},
                                    {"name", member.name},
                                    {"service", member.service},
                                    {"add", member.canAdd},
                                    {"control", member.canControl}});
    }
    QJsonArray queue;
    // what played before is kept by the host only
    for (int index = std::max(m_index, 0); index < m_queue.size(); ++index) {
        const Entry &entry = m_queue.at(index);
        queue.append(QJsonObject {{"key", entry.key},
                                  {"song", songJson(entry.song)},
                                  {"service", entry.service},
                                  {"server", entry.server},
                                  {"by", entry.by}});
    }
    return {{"t", "state"},
            {"name", m_jamName},
            {"everyone", m_everyone},
            {"members", members},
            {"queue", queue},
            {"current", m_index >= 0 ? 0 : -1},
            {"playing", m_playing},
            {"pos", double(position())}};
}

void WifiJam::broadcast()
{
    if (m_state != Hosting) {
        return;
    }
    const QString message = compact(stateMessage());
    for (const Member &member : std::as_const(m_members)) {
        if (member.socket) {
            member.socket->sendTextMessage(message);
        }
    }
    emit changed();
    follow();
}

// --- joining --------------------------------------------------------------------

void WifiJam::join(const QString &address)
{
    for (const QVariant &jam : std::as_const(m_found)) {
        const QVariantMap map = jam.toMap();
        if (map.value(QStringLiteral("address")).toString() == address) {
            joinAt(address, quint16(map.value(QStringLiteral("port")).toUInt()));
            return;
        }
    }
    joinAt(address, kPort);
}

void WifiJam::joinAt(const QString &address, quint16 port)
{
    if (m_state != Off) {
        leave();
    }
    m_leaving = false;
    m_members.clear();
    m_queue.clear();
    m_resolved.clear();
    m_index = -1;
    m_applied.clear();
    enter(Joining);
    m_host.open(QUrl(QStringLiteral("ws://%1:%2/ws").arg(address).arg(port)));
}

void WifiJam::hostMessage(const QString &text)
{
    const QJsonObject message = QJsonDocument::fromJson(text.toUtf8()).object();
    const QString type = message.value(QLatin1StringView("t")).toString();
    if (type == QLatin1StringView("you")) {
        m_ownId = message.value(QLatin1StringView("id")).toString(m_ownId);
        return;
    }
    if (type != QLatin1StringView("state")) {
        return;
    }
    m_jamName = clipped(message.value(QLatin1StringView("name")).toString(), 60);
    m_everyone = message.value(QLatin1StringView("everyone")).toBool();
    m_members.clear();
    for (const QJsonValue &value : message.value(QLatin1StringView("members")).toArray()) {
        const QJsonObject member = value.toObject();
        m_members.append(Member {member.value(QLatin1StringView("id")).toString(),
                                 clipped(member.value(QLatin1StringView("name")).toString(), 40),
                                 member.value(QLatin1StringView("service")).toString(),
                                 member.value(QLatin1StringView("add")).toBool(),
                                 member.value(QLatin1StringView("control")).toBool(), nullptr});
    }
    m_queue.clear();
    for (const QJsonValue &value : message.value(QLatin1StringView("queue")).toArray()) {
        const QJsonObject entry = value.toObject();
        m_queue.append(Entry {clipped(entry.value(QLatin1StringView("key")).toString(), 64),
                              songFrom(entry.value(QLatin1StringView("song")).toObject()),
                              entry.value(QLatin1StringView("service")).toString(),
                              clipped(entry.value(QLatin1StringView("server")).toString(), 300),
                              entry.value(QLatin1StringView("by")).toString()});
        if (m_queue.size() >= kMaxQueue) {
            break;
        }
    }
    m_index = m_queue.isEmpty() ? -1 : message.value(QLatin1StringView("current")).toInt(-1);
    setClock(message.value(QLatin1StringView("playing")).toBool(), qint64(message.value(QLatin1StringView("pos")).toDouble()));
    if (m_state == Joining) {
        m_followTimer.start();
        m_state = Joined;
    }
    emit changed();
    follow();
}

// --- everyone -------------------------------------------------------------------

void WifiJam::leave()
{
    if (m_state == Off) {
        return;
    }
    const bool hosting = m_state == Hosting;
    closeBridge();
    stopAll();
    if (hosting) {
        const QString bye = compact({{"t", "end"}});
        for (const Member &member : std::exchange(m_members, {})) {
            if (member.socket) {
                member.socket->sendTextMessage(bye);
                member.socket->close();
            }
        }
        m_http.close();
    } else {
        m_leaving = true;
        m_host.close();
    }
    m_members.clear();
    m_queue.clear();
    m_index = -1;
    enter(Off);
}

void WifiJam::stopAll()
{
    m_heartbeat.stop();
    m_followTimer.stop();
    m_end.stop();
    m_playing = false;
}

bool WifiJam::canAddSong(const Song &song) const
{
    // a file of the person's own has nothing the others could look up by
    return isActive() && canAdd() && song.isValid() && !song.isLocalFile();
}

void WifiJam::add(const Song &song)
{
    if (!canAddSong(song)) {
        return;
    }
    if (m_state == Hosting) {
        addEntry(song, ownService(), ownServer(), m_ownId);
    } else {
        m_host.sendTextMessage(compact({{"t", "add"}, {"song", songJson(song)}, {"service", ownService()}, {"server", ownServer()}}));
    }
    emit songAdded(song);
}

void WifiJam::command(const QString &action, int positionMs)
{
    if (!canControl()) {
        return;
    }
    if (m_state == Hosting) {
        apply(m_ownId, action, positionMs);
    } else if (m_state == Joined) {
        m_host.sendTextMessage(compact({{"t", "control"}, {"action", action}, {"pos", positionMs}}));
    }
}

bool WifiJam::steer(const QString &action, int positionMs)
{
    // the jam moving the own player itself, or a player that is not the jam's
    const bool follows = m_state == Hosting || (m_state == Joined && m_everyone);
    if (m_applying || !follows) {
        return false;
    }
    command(action, positionMs);
    return true;
}

void WifiJam::follow()
{
    const bool follows = m_state == Hosting || (m_state == Joined && m_everyone);
    if (m_bridge) {
        feedDevice();
    }
    if (!follows || m_index < 0 || m_index >= m_queue.size()) {
        return;
    }
    const Entry &entry = m_queue.at(m_index);
    if (!m_resolved.contains(entry.key)) {
        if (!m_resolving.contains(entry.key)) {
            m_resolving.insert(entry.key);
            detach(resolve(entry));
        }
        return;
    }
    const Song song = m_resolved.value(entry.key);
    const Song current = m_player->currentSong();
    const bool onIt = current.uri == song.uri && song.isValid();
    const qint64 at = position();
    m_applying = true;
    if (m_bridge && m_state == Hosting) {
        followDevice(entry, song, at);
    } else if (!song.isValid()) {
        // not in this person's music: silence until the next song
        if (m_applied != entry.key && m_player->isPlaying()) {
            m_player->pause();
        }
        m_applied = entry.key;
    } else if (m_applied != entry.key) {
        m_applied = entry.key;
        if (m_playing && (song.durationMs <= 0 || at < song.durationMs)) {
            m_player->playAt(song, int(at));
        } else if (!onIt) {
            m_player->playAt(song, int(at));
            m_player->pause();
        }
    } else if (song.durationMs > 0 && at >= song.durationMs - 1'500) {
        // this source's version is over before the jam's: it waits, and is
        // not started again
    } else if (onIt && !m_player->isLoading()) {
        // the person picked something else in the meantime: that is theirs
        if (m_playing != m_player->isPlaying()) {
            if (m_playing) {
                m_player->resume();
            } else {
                m_player->pause();
            }
        } else if (m_playing && std::abs(qint64(m_player->livePositionMs()) - at) > kDriftMs) {
            m_player->seek(int(at));
        }
    }
    m_applying = false;
}

// --- the bridge to spotify's app ----------------------------------------------------
//
// the host's songs play on swift's own spotify connect device, and a spotify
// jam is opened on it: who has spotify's app joins that with its link. what
// they add lands in the device's queue and is taken into this jam; this jam's
// songs are passed into that queue, so both list the same. the device's own
// moves (pause, skip, seek in spotify's app) are taken as the jam's.

bool WifiJam::canBridge() const
{
    JamSession *jam = JamSession::instance();
    return m_state == Hosting && ownService() == QLatin1StringView("spotify") && jam && jam->isAvailable();
}

QString WifiJam::bridgeLink() const
{
    JamSession *jam = JamSession::instance();
    return m_bridge && jam ? jam->inviteLink() : QString();
}

QString WifiJam::bridgeError() const
{
    JamSession *jam = JamSession::instance();
    return !m_bridgeError.isEmpty() ? m_bridgeError : m_bridge && jam ? jam->error() : QString();
}

void WifiJam::openBridge()
{
    JamSession *jam = JamSession::instance();
    if (m_bridge || !canBridge()) {
        return;
    }
    qCInfo(lcWifiJam) << "opening the jam to spotify's app";
    m_bridge = true;
    m_bridgeSeen = false;
    m_bridgeAsked = false;
    m_bridgeError.clear();
    m_deviceQueue.clear();
    m_fed.clear();
    // the own player goes over to the own device
    m_applied.clear();
    connect(jam, &JamSession::changed, this, [this, jam] {
        // ended in spotify's app, or by spotify
        if (m_bridgeSeen && !jam->isActive() && !jam->isBusy()) {
            qCInfo(lcWifiJam) << "the spotify jam ended";
            closeBridge();
            return;
        }
        m_bridgeSeen = m_bridgeSeen || jam->isActive();
        broadcast();
    });
    connect(jam, &JamSession::errorChanged, this, &WifiJam::changed);
    connect(jam, &JamSession::playerChanged, this, &WifiJam::takeFromSpotify);
    jam->setWatching(true);
    if (m_index < 0) {
        m_bridgeError = tr("Add a song first: the Spotify jam starts with it.");
    }
    broadcast();
}

void WifiJam::closeBridge()
{
    if (!m_bridge) {
        return;
    }
    qCInfo(lcWifiJam) << "closing the jam to spotify's app";
    m_bridge = false;
    m_bridgeError.clear();
    if (JamSession *jam = JamSession::instance()) {
        jam->disconnect(this);
        jam->setWatching(false);
        if (jam->isActive() && jam->isOwner()) {
            jam->leave();
        }
    }
    m_deviceQueue.clear();
    m_fed.clear();
    // back to the phone's own player
    m_applied.clear();
    if (m_state == Hosting) {
        broadcast();
    } else {
        emit changed();
    }
}

QString WifiJam::resolvedUri(int index) const
{
    if (index < 0 || index >= m_queue.size()) {
        return {};
    }
    return m_resolved.value(m_queue.at(index).key).uri;
}

QList<WifiJam::Member> WifiJam::spotifyAppMembers() const
{
    QList<Member> list;
    JamSession *jam = JamSession::instance();
    if (!m_bridge || !jam || !jam->isActive()) {
        return list;
    }
    JamMemberModel *model = jam->members();
    for (int row = 0; row < model->rowCount(); ++row) {
        const QModelIndex index = model->index(row);
        if (!model->data(index, JamMemberModel::IsCurrentUserRole).toBool()) {
            const QString name = model->data(index, JamMemberModel::NameRole).toString();
            list.append(Member {kSpotifyApp + QLatin1Char(':') + name, name, kSpotifyApp, true, true, nullptr});
        }
    }
    return list;
}

void WifiJam::followDevice(const Entry &entry, const Song &song, qint64 at)
{
    const Song current = m_player->currentSong();
    const bool onDevice = m_player->isRemote();
    const bool onIt = song.isValid() && onDevice && current.uri == song.uri;
    // what the device does a moment after being told is the telling's echo
    const bool settled = !m_lastDeviceCommand.isValid() || m_lastDeviceCommand.elapsed() > 2'500;
    const qint64 live = m_player->livePositionMs();
    if (onDevice != m_wasOnDevice) {
        m_wasOnDevice = onDevice;
        qCInfo(lcWifiJam) << (onDevice ? "the own spotify device plays" : "the own spotify device stopped");
    }

    if (m_applied != entry.key) {
        m_applied = entry.key;
        m_deviceRev = m_clockRev;
        m_lastDeviceCommand.start();
        if (!song.isValid()) {
            // not on spotify: the spotify jam waits until the next song
            if (m_player->isPlaying()) {
                m_player->pause();
            }
            return;
        }
        if (onIt) {
            // the device went on to it by itself
            if (m_player->isPlaying() != m_playing) {
                m_playing ? m_player->resume() : m_player->pause();
            }
            if (std::abs(live - at) > kDriftMs) {
                m_player->seek(int(at));
            }
            return;
        }
        // in the spotify jam's queue already: skipped to, so it plays once
        const auto queued = std::find_if(m_deviceQueue.cbegin(), m_deviceQueue.cend(),
                                         [&](const Queued &item) { return item.uri == song.uri; });
        if (onDevice && queued != m_deviceQueue.cend()) {
            const auto skips = int(queued - m_deviceQueue.cbegin()) + 1;
            m_deviceQueue.remove(0, skips);
            for (int skip = 0; skip < skips; ++skip) {
                m_player->skipForward();
            }
            return;
        }
        if (!m_player->playOnOwnDevice(song, int(at), m_playing)) {
            m_bridgeError = tr("Swift can't be a Spotify device on this phone right now, so the Spotify jam has "
                               "nowhere to play.");
            emit changed();
            return;
        }
        if (!m_bridgeAsked) {
            // once the device plays, it is where the account plays: the
            // spotify jam opens there
            m_bridgeAsked = true;
            m_bridgeError.clear();
            QTimer::singleShot(2'500, this, [this] {
                JamSession *jam = JamSession::instance();
                if (m_bridge && jam && !jam->isActive()) {
                    jam->start();
                }
            });
        }
        return;
    }
    if (!song.isValid() || !onDevice || m_player->isLoading()) {
        return;
    }
    if (!onIt) {
        // spotify's app moved the device on to the jam's next song: a skip
        if (settled && m_index + 1 < m_queue.size() && current.uri == resolvedUri(m_index + 1)) {
            qCInfo(lcWifiJam) << "spotify's app went on to" << current.name;
            if (!m_deviceQueue.isEmpty() && m_deviceQueue.first().uri == current.uri) {
                m_deviceQueue.removeFirst();
            }
            m_applied = m_queue.at(m_index + 1).key;
            QTimer::singleShot(0, this, &WifiJam::advance);
        }
        return;
    }
    if (m_deviceRev != m_clockRev) {
        // the jam moved: the device goes along
        m_deviceRev = m_clockRev;
        m_lastDeviceCommand.start();
        if (m_player->isPlaying() != m_playing) {
            m_playing ? m_player->resume() : m_player->pause();
        }
        if (std::abs(live - at) > kDriftMs) {
            m_player->seek(int(at));
        }
    } else if (settled && (m_player->isPlaying() != m_playing || (m_playing && std::abs(live - at) > kDriftMs))) {
        // the device moved, in spotify's app: the jam goes along
        qCInfo(lcWifiJam) << "spotify's app set the jam to" << (m_player->isPlaying() ? "playing" : "paused") << "at"
                          << live;
        setClock(m_player->isPlaying(), live);
        m_deviceRev = m_clockRev;
        QTimer::singleShot(0, this, &WifiJam::broadcast);
    }
}

void WifiJam::feedDevice()
{
    JamSession *jam = JamSession::instance();
    if (!jam || !jam->isActive() || !jam->isOwner()) {
        return;
    }
    // one a second, so they reach the spotify jam in order
    for (int index = m_index + 1; index < m_queue.size(); ++index) {
        const Entry &entry = m_queue.at(index);
        if (m_fed.contains(entry.key)) {
            continue;
        }
        if (!m_resolved.contains(entry.key)) {
            if (!m_resolving.contains(entry.key)) {
                m_resolving.insert(entry.key);
                detach(resolve(entry));
            }
            return;
        }
        m_fed.insert(entry.key);
        const Song song = m_resolved.value(entry.key);
        if (song.isValid()) {
            jam->queueQuietly(song);
            m_deviceQueue.append(Queued {song.uri, m_clock.elapsed()});
            return;
        }
    }
}

void WifiJam::takeFromSpotify()
{
    JamSession *jam = JamSession::instance();
    if (!m_bridge || !jam || m_state != Hosting) {
        return;
    }
    QStringList rest = jam->queuedUris();
    // passed on a while ago and no longer queued: the device played it
    const qint64 now = m_clock.elapsed();
    QList<Queued> kept;
    for (const Queued &item : std::as_const(m_deviceQueue)) {
        const qsizetype at = rest.indexOf(item.uri);
        if (at >= 0) {
            rest.removeAt(at);
            kept.append(item);
        } else if (now - item.since < 10'000) {
            // spotify does not show it yet
            kept.append(item);
        }
    }
    m_deviceQueue = kept;
    // the rest was added in spotify's app
    SongListModel *upNext = jam->upNext();
    for (const QString &uri : std::as_const(rest)) {
        for (int row = 0; row < upNext->rowCount(); ++row) {
            const Song song = upNext->at(row);
            if (song.uri != uri) {
                continue;
            }
            const qsizetype before = m_queue.size();
            addEntry(song, QStringLiteral("spotify"), {}, kSpotifyApp);
            if (m_queue.size() > before) {
                qCInfo(lcWifiJam) << "spotify's app added" << song.name;
                m_resolved.insert(m_queue.last().key, song);
                m_fed.insert(m_queue.last().key);
                m_deviceQueue.append(Queued {uri, now});
            }
            break;
        }
    }
}

QCoro::Task<> WifiJam::resolve(Entry entry)
{
    Song found;
    const bool sameSource = entry.service == ownService()
                         && (entry.service == QLatin1StringView("spotify") || entry.server == ownServer());
    QPointer<WifiJam> self(this);
    if (sameSource && entry.song.isValid()) {
        found = entry.song;
    } else if (m_session->isConnected()) {
        const QStringList artists = artistNames(entry.song);
        // with the artist first, which finds it among many of one name; the
        // title alone for a server that searches names only
        QStringList queries;
        if (!artists.isEmpty()) {
            queries += entry.song.name + QLatin1Char(' ') + entry.song.artists.section(QLatin1Char(','), 0, 0);
        }
        queries += entry.song.name;
        int best = -1;
        for (const QString &query : std::as_const(queries)) {
            try {
                const SearchResults results = co_await m_session->withLibraryAccessToken<SearchResults>(
                    [session = m_session, query](QString token) { return session->webApi().search(query, token); });
                if (!self) {
                    co_return;
                }
                for (const Song &candidate : results.songs) {
                    const int score = matchScore(entry.song, candidate);
                    if (score > best) {
                        best = score;
                        found = candidate;
                    }
                }
            } catch (const std::exception &error) {
                qCWarning(lcWifiJam) << "could not look up" << entry.song.name << error.what();
                if (!self) {
                    co_return;
                }
            }
            if (best >= 0) {
                break;
            }
        }
    }
    qCInfo(lcWifiJam) << "looked up" << entry.song.name << "–" << entry.song.artists << "->" << found.uri;
    m_resolving.remove(entry.key);
    m_resolved.insert(entry.key, found);
    emit changed();
    follow();
}

int WifiJam::matchScore(const Song &wanted, const Song &found)
{
    const QString a = normalized(wanted.name);
    const QString b = normalized(found.name);
    if (a.isEmpty() || b.isEmpty() || found.isLocalFile()) {
        return -1;
    }
    int score;
    if (a == b) {
        score = 100;
    } else if (a.startsWith(b) || b.startsWith(a)) {
        score = 60;
    } else {
        return -1;
    }
    const QStringList want = artistNames(wanted);
    const QStringList have = artistNames(found);
    const bool artistMatches = want.isEmpty() || std::any_of(want.cbegin(), want.cend(), [&](const QString &name) {
        return std::any_of(have.cbegin(), have.cend(), [&](const QString &other) {
            return name == other || name.contains(other) || other.contains(name);
        });
    });
    if (!artistMatches) {
        return -1;
    }
    score += 50;
    if (wanted.durationMs > 0 && found.durationMs > 0) {
        const int apart = std::abs(wanted.durationMs - found.durationMs) / 1000;
        score -= std::min(apart, 40);
    }
    return score;
}

} // namespace swift
