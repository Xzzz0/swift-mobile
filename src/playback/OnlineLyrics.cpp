#include "playback/OnlineLyrics.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrlQuery>

#include <QCoroNetworkReply>

#include <algorithm>
#include <cstdlib>
#include <memory>

namespace swift {

namespace {

constexpr qint64 kRetryNothingFoundAfterSecs = 7 * 24 * 60 * 60;

QString cacheFile(const QString &artists, const QString &title)
{
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/word-lyrics");
    QDir().mkpath(folder);
    const QString key = OnlineLyrics::matchKey(artists.section(u',', 0, 0)) + u'-' + OnlineLyrics::matchKey(title);
    return QDir(folder).filePath(key.left(180) + QStringLiteral(".yrc"));
}

/// nothing when the request fails
QCoro::Task<std::optional<QByteArray>> get(QUrl url)
{
    QNetworkRequest request(url);
    request.setTransferTimeout(10'000);
    request.setHeader(QNetworkRequest::UserAgentHeader, QByteArray("Mozilla/5.0 (X11; Linux x86_64)"));
    request.setRawHeader("Referer", "https://music.163.com/");
    std::unique_ptr<QNetworkReply> reply(OnlineLyrics::network()->get(request));
    co_await qCoro(reply.get()).waitForFinished();
    if (reply->error() != QNetworkReply::NoError) {
        co_return std::nullopt;
    }
    co_return reply->readAll();
}

/// the yrc of the netease song that is this one: empty when there is none,
/// nothing when netease could not be asked
QCoro::Task<std::optional<QString>> lookUp(QString artists, QString title, int durationMs)
{
    const QString firstArtist = artists.section(u',', 0, 0).trimmed();
    QUrl search(QStringLiteral("https://music.163.com/api/search/get"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("s"), firstArtist + u' ' + title);
    query.addQueryItem(QStringLiteral("type"), QStringLiteral("1"));
    query.addQueryItem(QStringLiteral("limit"), QStringLiteral("10"));
    search.setQuery(query);
    const std::optional<QByteArray> found = co_await get(search);
    if (!found) {
        co_return std::nullopt;
    }
    const QJsonArray songs = QJsonDocument::fromJson(*found)
                                 .object().value(QStringLiteral("result")).toObject()
                                 .value(QStringLiteral("songs")).toArray();

    const QString wantedTitle = OnlineLyrics::matchKey(title);
    QStringList wantedArtists;
    for (const QString &artist : artists.split(u',', Qt::SkipEmptyParts)) {
        wantedArtists.append(OnlineLyrics::matchKey(artist));
    }
    // the recording closest in length is the likeliest to be timed alike
    QList<QJsonObject> candidates;
    for (const QJsonValue &value : songs) {
        candidates.append(value.toObject());
    }
    const auto lengthApart = [durationMs](const QJsonObject &song) {
        const int duration = song.value(QStringLiteral("duration")).toInt();
        return durationMs > 0 && duration > 0 ? std::abs(duration - durationMs) : 0;
    };
    std::stable_sort(candidates.begin(), candidates.end(), [&](const QJsonObject &a, const QJsonObject &b) {
        return lengthApart(a) < lengthApart(b);
    });
    for (const QJsonObject &song : std::as_const(candidates)) {
        if (OnlineLyrics::matchKey(song.value(QStringLiteral("name")).toString()) != wantedTitle) {
            continue;
        }
        bool sameArtist = false;
        for (const QJsonValue &artist : song.value(QStringLiteral("artists")).toArray()) {
            sameArtist = sameArtist
                || wantedArtists.contains(OnlineLyrics::matchKey(artist.toObject().value(QStringLiteral("name")).toString()));
        }
        // another recording of the song is timed otherwise
        const int duration = song.value(QStringLiteral("duration")).toInt();
        if (!sameArtist || (durationMs > 0 && duration > 0 && std::abs(duration - durationMs) > 4000)) {
            continue;
        }
        QUrl lyricsUrl(QStringLiteral("https://music.163.com/api/song/lyric/v1"));
        QUrlQuery lyricsQuery;
        lyricsQuery.addQueryItem(QStringLiteral("id"), QString::number(song.value(QStringLiteral("id")).toInteger()));
        lyricsQuery.addQueryItem(QStringLiteral("lv"), QStringLiteral("-1"));
        lyricsQuery.addQueryItem(QStringLiteral("yv"), QStringLiteral("-1"));
        lyricsQuery.addQueryItem(QStringLiteral("tv"), QStringLiteral("0"));
        lyricsUrl.setQuery(lyricsQuery);
        const std::optional<QByteArray> response = co_await get(lyricsUrl);
        if (!response) {
            co_return std::nullopt;
        }
        const QString yrc = QJsonDocument::fromJson(*response)
                                .object().value(QStringLiteral("yrc")).toObject()
                                .value(QStringLiteral("lyric")).toString();
        if (Lyrics::fromYrc(yrc)) {
            co_return yrc;
        }
    }
    co_return QString();
}

} // namespace

QNetworkAccessManager *OnlineLyrics::network()
{
    static QNetworkAccessManager *manager = new QNetworkAccessManager(QCoreApplication::instance());
    return manager;
}

QString OnlineLyrics::matchKey(const QString &name)
{
    static const QRegularExpression extra(QStringLiteral(
        R"(\s*[\(\[][^\)\]]*(feat|ft\.|with|remaster|version|edit|mix|live|explicit|mono|stereo)[^\)\]]*[\)\]]|\s+-\s+.*(remaster|version|edit|mix|live|mono|stereo).*$)"),
        QRegularExpression::CaseInsensitiveOption);
    QString stripped = name;
    stripped.remove(extra);
    QString key;
    for (const QChar character : stripped) {
        if (character.isLetterOrNumber()) {
            key.append(character.toLower());
        }
    }
    return key;
}

QCoro::Task<std::optional<Lyrics>> OnlineLyrics::wordByWord(QString artists, QString title, int durationMs)
{
    if (title.trimmed().isEmpty() || artists.trimmed().isEmpty()) {
        co_return std::nullopt;
    }
    const QString path = cacheFile(artists, title);
    const QFileInfo cached(path);
    if (cached.exists()
        && (cached.size() > 0
            || cached.lastModified().secsTo(QDateTime::currentDateTime()) < kRetryNothingFoundAfterSecs)) {
        QFile file(path);
        if (cached.size() == 0 || !file.open(QIODevice::ReadOnly)) {
            co_return std::nullopt;
        }
        co_return Lyrics::fromYrc(QString::fromUtf8(file.readAll()));
    }
    const std::optional<QString> yrc = co_await lookUp(artists, title, durationMs);
    if (!yrc) {
        // asked again next time
        co_return std::nullopt;
    }
    // an empty file says nothing was found
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(yrc->toUtf8());
    }
    co_return Lyrics::fromYrc(*yrc);
}

} // namespace swift
