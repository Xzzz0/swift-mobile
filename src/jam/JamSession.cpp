#include "jam/JamSession.h"

#include "core/PlaybackCore.h"
#include "library/SongListModel.h"
#include "spotify/SpotifyError.h"
#include "spotify/SpotifyJson.h"
#include "spotify/SpotifySession.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QQmlEngine>
#include <QRandomGenerator>
#include <QRegularExpression>

namespace swift {

Q_LOGGING_CATEGORY(lcJam, "swift.jam")

namespace {

JamSession *s_instance = nullptr;

/// while the jam panel is open, and while it is not
constexpr int kWatchingPollMs = 3000;
constexpr int kIdlePollMs = 30000;
/// songs of the jam's queue shown
constexpr int kUpNextCount = 30;

QString compact(const QJsonObject &object)
{
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

} // namespace

// --- members ----------------------------------------------------------------------

JamMemberModel::JamMemberModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int JamMemberModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_members.size());
}

QVariant JamMemberModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_members.size()) {
        return {};
    }
    const Member &member = m_members.at(index.row());
    switch (role) {
    case NameRole: return member.name;
    case ImageUrlRole: return member.imageUrl;
    case IsCurrentUserRole: return member.isCurrentUser;
    case IsOwnerRole: return member.isOwner;
    case ControlsRole: return member.controls;
    default: return {};
    }
}

QHash<int, QByteArray> JamMemberModel::roleNames() const
{
    return {{NameRole, "name"},
            {ImageUrlRole, "imageUrl"},
            {IsCurrentUserRole, "isCurrentUser"},
            {IsOwnerRole, "isOwner"},
            {ControlsRole, "controls"}};
}

void JamMemberModel::setMembers(const QList<Member> &members)
{
    if (members == m_members) {
        return;
    }
    const bool countChanges = members.size() != m_members.size();
    beginResetModel();
    m_members = members;
    endResetModel();
    if (countChanges) {
        emit countChanged();
    }
}

// --- the jam ------------------------------------------------------------------------

JamSession::JamSession(SpotifySession *session, QObject *parent)
    : QObject(parent)
    , m_session(session)
    , m_members(new JamMemberModel(this))
    , m_upNext(new SongListModel(this))
{
    if (!s_instance) {
        s_instance = this;
    }
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, &JamSession::refresh);
    connect(m_session, &SpotifySession::connectedChanged, this, [this] {
        emit availableChanged();
        if (m_session->isSpotifyConnected()) {
            refresh();
        } else {
            m_refresh.cancel();
            m_poll.stop();
        }
    });
    if (m_session->isSpotifyConnected()) {
        reschedule();
    }
}

JamSession::~JamSession()
{
    m_refresh.cancel();
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

JamSession *JamSession::instance()
{
    return s_instance;
}

JamSession *JamSession::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

bool JamSession::isAvailable() const
{
    return m_session->isSpotifyConnected();
}

QString JamSession::inviteLink() const
{
    return m_joinToken.isEmpty() ? QString() : QStringLiteral("https://open.spotify.com/socialsession/") + m_joinToken;
}

void JamSession::setWatching(bool watching)
{
    if (m_watching == watching) {
        return;
    }
    m_watching = watching;
    emit watchingChanged();
    if (m_watching) {
        // opened: what is true now, not half a minute ago
        refresh();
    } else {
        reschedule();
    }
}

void JamSession::reschedule()
{
    if (m_session->isSpotifyConnected()) {
        m_poll.start(m_watching ? kWatchingPollMs : kIdlePollMs);
    }
}

QString JamSession::codeFrom(const QString &linkOrCode)
{
    // https://open.spotify.com/socialsession/<code>?si=…, spotify:socialsession:<code>,
    // hm://social-connect/v2/sessions/join/<code>, or the code alone
    static const QRegularExpression inLink(QStringLiteral(R"((?:socialsession[/:]|sessions/join/)([A-Za-z0-9]+))"));
    static const QRegularExpression alone(QStringLiteral(R"(^[A-Za-z0-9]{8,64}$)"));
    const QString text = linkOrCode.trimmed();
    if (const auto match = inLink.match(text); match.hasMatch()) {
        return match.captured(1);
    }
    return alone.match(text).hasMatch() ? text : QString();
}

bool JamSession::canAdd(const Song &song) const
{
    return isActive() && song.uri.startsWith(QLatin1StringView("spotify:track:"));
}

void JamSession::setBusy(bool busy)
{
    if (m_busy != busy) {
        m_busy = busy;
        emit busyChanged();
    }
}

void JamSession::setError(const QString &error)
{
    if (m_error != error) {
        m_error = error;
        emit errorChanged();
    }
}

void JamSession::clearError()
{
    setError({});
}

QCoro::Task<JamSession::Answer> JamSession::ask(QString request)
{
    QString reply;
    try {
        reply = co_await m_session->core()->socialConnectJson(request);
    } catch (const Cancelled &) {
        co_return Answer {};
    } catch (const SpotifyError &error) {
        qCWarning(lcJam).noquote() << request.section(u'\n', 0, 0) << "failed:" << error.message();
        co_return Answer {};
    }
    const QString status = reply.section(u'\n', 0, 0);
    co_return Answer {status.toInt(), reply.section(u'\n', 1)};
}

QCoro::Task<QString> JamSession::deviceId()
{
    if (m_deviceId.isEmpty()) {
        const Answer answer = co_await ask(QStringLiteral("DEVICE"));
        if (answer.status == 200) {
            m_deviceId = answer.body.trimmed();
        }
    }
    co_return m_deviceId;
}

void JamSession::refresh()
{
    if (!m_session->isSpotifyConnected()) {
        return;
    }
    m_poll.stop();
    detach(runRefresh(m_refresh.renew()));
}

QCoro::Task<> JamSession::runRefresh(CancelToken token)
{
    const Answer current = co_await ask(QStringLiteral("GET social-connect/v2/sessions/current"));
    if (isCancelled(token)) {
        co_return;
    }
    if (current.status == 404) {
        // no jam: spotify has none for this account
        if (!m_checked || isActive()) {
            qCInfo(lcJam) << "not in a jam";
        }
        forgetSession();
    } else if (current.status == 200) {
        adoptSession(QJsonDocument::fromJson(current.body.toUtf8()).object());
        // what it plays is the host's player, which is the account's own
        // only when the jam is: a guest sees the jam, not what it plays
        const Answer cluster = co_await ask(QStringLiteral("GET connect-state/v1/cluster"));
        if (isCancelled(token)) {
            co_return;
        }
        if (cluster.status == 200) {
            adoptPlayer(QJsonDocument::fromJson(cluster.body.toUtf8()).object());
            QStringList wanted;
            if (!m_nowPlayingUri.isEmpty() && !m_songs.contains(m_nowPlayingUri)) {
                wanted.append(m_nowPlayingUri);
            }
            for (const QString &uri : std::as_const(m_upNextUris)) {
                if (!m_songs.contains(uri)) {
                    wanted.append(uri);
                }
            }
            co_await resolveSongs(wanted, token);
            if (isCancelled(token)) {
                co_return;
            }
        }
    }
    if (current.status != 200 && current.status != 404) {
        qCInfo(lcJam).noquote() << "asking after the jam answered" << current.status << current.body.left(200);
    }
    // anything else (a failed request): what was known stays until the next
    if (!m_checked) {
        m_checked = true;
        emit changed();
    }
    m_refresh.finish(token);
    reschedule();
}

void JamSession::adoptSession(const QJsonObject &session)
{
    const QString ownerId = session.value(QStringLiteral("session_owner_id")).toString();
    QList<JamMemberModel::Member> members;
    for (const QJsonValue &value : session.value(QStringLiteral("session_members")).toArray()) {
        const QJsonObject member = value.toObject();
        const QString id = member.value(QStringLiteral("id")).toString();
        QString name = member.value(QStringLiteral("display_name")).toString();
        if (name.isEmpty()) {
            name = member.value(QStringLiteral("username")).toString();
        }
        members.append({id, name, QUrl(member.value(QStringLiteral("image_url")).toString()),
                        member.value(QStringLiteral("is_current_user")).toBool(), id == ownerId,
                        member.value(QStringLiteral("is_controlling")).toBool()});
    }
    // the host first, then whoever joined first
    std::stable_sort(members.begin(), members.end(),
                     [](const auto &a, const auto &b) { return a.isOwner && !b.isOwner; });
    m_members->setMembers(members);

    const QJsonObject host = session.value(QStringLiteral("host_device_info")).toObject();
    m_sessionId = session.value(QStringLiteral("session_id")).toString();
    m_joinToken = session.value(QStringLiteral("join_session_token")).toString();
    m_isOwner = session.value(QStringLiteral("is_session_owner")).toBool();
    m_canControl = m_isOwner || session.value(QStringLiteral("is_controlling")).toBool();
    m_hostDeviceId = session.value(QStringLiteral("hostActiveDeviceId")).toString();
    if (m_hostDeviceId.isEmpty()) {
        m_hostDeviceId = host.value(QStringLiteral("device_id")).toString();
    }
    m_hostDeviceName = host.value(QStringLiteral("device_name")).toString();
    m_hostDeviceType = host.value(QStringLiteral("device_type")).toString();
    m_maxMembers = session.value(QStringLiteral("maxMemberCount")).toInt();
    m_paused = session.value(QStringLiteral("is_paused")).toBool(m_paused);
    if (!m_checked || m_members->count() != int(members.size()) || m_loggedHost != m_hostDeviceId) {
        m_loggedHost = m_hostDeviceId;
        qCInfo(lcJam).noquote() << "in a jam on" << m_hostDeviceName << m_hostDeviceType << m_hostDeviceId << "with"
                                << members.size() << "listening";
    }
    m_checked = true;
    emit changed();
}

void JamSession::forgetSession()
{
    m_sessionId.clear();
    m_joinToken.clear();
    m_isOwner = false;
    m_canControl = false;
    m_hostDeviceId.clear();
    m_hostDeviceName.clear();
    m_hostDeviceType.clear();
    m_maxMembers = 0;
    m_members->setMembers({});
    m_checked = true;
    const bool hadPlayer = m_nowPlaying.isValid() || m_upNext->rowCount() > 0;
    m_nowPlaying = {};
    m_nowPlayingUri.clear();
    m_upNextUris.clear();
    m_queuedUris.clear();
    m_upNext->setSongs({});
    emit changed();
    if (hadPlayer) {
        emit playerChanged();
    }
}

void JamSession::adoptPlayer(const QJsonObject &cluster)
{
    const QJsonObject state = cluster.value(QStringLiteral("player_state")).toObject();
    const QString jamMode = state.value(QStringLiteral("options")).toObject()
                                .value(QStringLiteral("modes")).toObject()
                                .value(QStringLiteral("jam")).toString();
    const QString active = cluster.value(QStringLiteral("active_device_id")).toString();
    if (active != m_activeDeviceSeen) {
        m_activeDeviceSeen = active;
        qCInfo(lcJam).noquote() << "the account plays on" << active << "(the jam's:" << m_hostDeviceId
                                << ", jam mode" << jamMode << ")";
    }
    // a jam on swift's own device: librespot does not say "jam" in its state
    const bool onHost = !m_hostDeviceId.isEmpty() && active == m_hostDeviceId;
    if (!m_isOwner || (jamMode != QLatin1StringView("on") && !onHost)) {
        m_nowPlayingUri.clear();
        m_upNextUris.clear();
        m_queuedUris.clear();
        return;
    }
    m_nowPlayingUri = state.value(QStringLiteral("track")).toObject().value(QStringLiteral("uri")).toString();
    m_paused = state.value(QStringLiteral("is_paused")).toBool();
    m_upNextUris.clear();
    m_queuedUris.clear();
    for (const QJsonValue &value : state.value(QStringLiteral("next_tracks")).toArray()) {
        const QString uri = value.toObject().value(QStringLiteral("uri")).toString();
        if (uri.startsWith(QLatin1StringView("spotify:track:"))) {
            m_upNextUris.append(uri);
            if (value.toObject().value(QStringLiteral("provider")).toString() == QLatin1StringView("queue")) {
                m_queuedUris.append(uri);
            }
        }
        if (m_upNextUris.size() >= kUpNextCount) {
            break;
        }
    }
}

QCoro::Task<> JamSession::resolveSongs(QStringList uris, CancelToken token)
{
    if (!uris.isEmpty()) {
        QString payload;
        try {
            payload = co_await m_session->core()->tracksJson(uris.join(u','));
        } catch (const Cancelled &) {
            co_return;
        } catch (const SpotifyError &error) {
            qCWarning(lcJam).noquote() << "looking up the jam's songs:" << error.message();
        }
        if (isCancelled(token)) {
            co_return;
        }
        for (const QJsonValue &value :
             QJsonDocument::fromJson(payload.toUtf8()).object().value(QStringLiteral("tracks")).toArray()) {
            if (const auto song = json::track(value.toObject())) {
                m_songs.insert(song->uri, *song);
            }
        }
    }
    const Song now = m_songs.value(m_nowPlayingUri);
    QList<Song> next;
    for (const QString &uri : std::as_const(m_upNextUris)) {
        if (m_songs.contains(uri)) {
            next.append(m_songs.value(uri));
        }
    }
    QList<Song> shown;
    for (int row = 0; row < m_upNext->rowCount(); ++row) {
        shown.append(m_upNext->at(row));
    }
    bool nextChanged = shown.size() != next.size();
    for (qsizetype index = 0; !nextChanged && index < next.size(); ++index) {
        nextChanged = shown.at(index).uri != next.at(index).uri;
    }
    if (now.uri != m_nowPlaying.uri || nextChanged) {
        qCInfo(lcJam).noquote() << "the jam plays" << (now.isValid() ? now.name : QStringLiteral("(unknown)"))
                                << "with" << next.size() << "songs to come";
    }
    m_nowPlaying = now;
    if (nextChanged) {
        m_upNext->setSongs(next);
    }
    // paused or not is told with the song
    emit playerChanged();
}

// --- what the person does -----------------------------------------------------------

void JamSession::start()
{
    detach(runAction(QStringLiteral("GET social-connect/v2/sessions/current_or_new?activate=true"),
                     tr("Spotify would not start a jam. Play something in Spotify on a phone, speaker or computer "
                        "first: the jam plays there."),
                     false));
}

void JamSession::join(const QString &linkOrCode)
{
    const QString code = codeFrom(linkOrCode);
    if (code.isEmpty()) {
        setError(tr("That isn't a jam link. Ask for the link from Spotify's \"Invite\" or the jam's code."));
        return;
    }
    detach(runAction(QStringLiteral("POST social-connect/v2/sessions/join/%1\n{}").arg(code),
                     tr("Couldn't join that jam. It may have ended, or be full."), false));
}

void JamSession::leave()
{
    if (!isActive()) {
        return;
    }
    // the host's leaving ends it for everyone; a guest just goes
    detach(runAction(m_isOwner ? QStringLiteral("DELETE social-connect/v2/sessions/%1").arg(m_sessionId)
                               : QStringLiteral("POST social-connect/v2/sessions/%1/leave\n{}").arg(m_sessionId),
                     m_isOwner ? tr("Couldn't end the jam.") : tr("Couldn't leave the jam."), true));
}

QCoro::Task<> JamSession::runAction(QString request, QString failure, bool forgetJam)
{
    if (m_busy) {
        co_return;
    }
    setBusy(true);
    setError({});
    m_refresh.cancel();
    // a session that died while the app idled is brought back first; with
    // none at all there is nothing to bring back, and the request says so
    if (m_session->isSpotifyConnected()) {
        try {
            co_await m_session->ensureFreshPlaybackConnection();
        } catch (const std::exception &) {
        }
    }
    const Answer answer = co_await ask(request);
    if (answer.status == 200) {
        if (forgetJam) {
            forgetSession();
        } else {
            adoptSession(QJsonDocument::fromJson(answer.body.toUtf8()).object());
        }
    } else if (forgetJam && answer.status == 404) {
        // gone already
        forgetSession();
    } else {
        qCWarning(lcJam).noquote() << request.section(u'\n', 0, 0) << "answered" << answer.status
                                   << answer.body.left(300);
        setError(failure);
    }
    setBusy(false);
    refresh();
}

void JamSession::addSong(const Song &song)
{
    if (!canAdd(song)) {
        return;
    }
    QJsonObject track {{QStringLiteral("uri"), song.uri},
                       {QStringLiteral("metadata"), QJsonObject {{QStringLiteral("is_queued"), QStringLiteral("true")}}},
                       {QStringLiteral("provider"), QStringLiteral("queue")}};
    detach(runCommand(QStringLiteral("add_to_queue"), {{QStringLiteral("track"), track}},
                      tr("Couldn't add \"%1\" to the jam.").arg(song.name), song));
}

void JamSession::queueQuietly(const Song &song)
{
    if (!canAdd(song)) {
        return;
    }
    QJsonObject track {{QStringLiteral("uri"), song.uri},
                       {QStringLiteral("metadata"), QJsonObject {{QStringLiteral("is_queued"), QStringLiteral("true")}}},
                       {QStringLiteral("provider"), QStringLiteral("queue")}};
    detach(runCommand(QStringLiteral("add_to_queue"), {{QStringLiteral("track"), track}},
                      tr("Couldn't add \"%1\" to the jam.").arg(song.name), std::nullopt));
}

void JamSession::togglePause()
{
    detach(runCommand(m_paused ? QStringLiteral("resume") : QStringLiteral("pause"), {},
                      tr("The jam's player didn't answer."), std::nullopt));
}

void JamSession::skipNext()
{
    detach(runCommand(QStringLiteral("skip_next"), {}, tr("The jam's player didn't answer."), std::nullopt));
}

void JamSession::skipPrevious()
{
    detach(runCommand(QStringLiteral("skip_prev"), {}, tr("The jam's player didn't answer."), std::nullopt));
}

QCoro::Task<> JamSession::runCommand(QString endpoint, QJsonObject extra, QString failure, std::optional<Song> added)
{
    if (!isActive()) {
        co_return;
    }
    setError({});
    const QString from = co_await deviceId();
    QJsonObject command = extra;
    command.insert(QStringLiteral("endpoint"), endpoint);
    QString request;
    if (m_isOwner && !m_hostDeviceId.isEmpty()) {
        // the account's own jam plays on one of its own devices: the command
        // goes straight to that player, the way spotify's apps send theirs
        request = QStringLiteral("POST connect-state/v1/player/command/from/%1/to/%2\n%3")
                      .arg(from, m_hostDeviceId, compact({{QStringLiteral("command"), command}}));
    } else {
        // someone else's jam: through the jam, which hands it to its host
        QString intent;
        for (int index = 0; index < 4; ++index) {
            intent += QStringLiteral("%1").arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
        }
        request = QStringLiteral("POST social-connect/v2/sessions/%1/commands/from/%2\n%3")
                      .arg(m_sessionId, from,
                           compact({{QStringLiteral("command"), command},
                                    {QStringLiteral("connection_type"), QStringLiteral("wlan")},
                                    {QStringLiteral("intent_id"), intent}}));
    }
    const Answer answer = co_await ask(request);
    if (answer.status != 200) {
        qCWarning(lcJam).noquote() << endpoint << "answered" << answer.status << answer.body.left(300);
        setError(failure);
        co_return;
    }
    if (added) {
        emit songAdded(*added);
    }
    // the player takes a moment to show it
    QTimer::singleShot(700, this, &JamSession::refresh);
}

} // namespace swift
