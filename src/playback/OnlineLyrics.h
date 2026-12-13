#pragma once

#include "playback/Lyrics.h"

#include <QString>

#include <QCoroTask>

#include <optional>

class QNetworkAccessManager;

namespace swift {

/// lyrics timed word by word, looked up online when neither spotify nor the
/// person's own files have them. netease has them for many songs, free and
/// without a login. what is found, and what is not, is kept in the cache
/// folder, so a song is asked about once (or again after a week, if nothing
/// was found).
class OnlineLyrics {
public:
    /// a shared network manager that outlives every player, so a lookup left
    /// running never finds its manager gone
    static QNetworkAccessManager *network();

    static QCoro::Task<std::optional<Lyrics>> wordByWord(QString artists, QString title, int durationMs);

    /// letters and digits alone, in lower case, with "(feat. ...)",
    /// "- Remastered 2011" and the like taken off
    static QString matchKey(const QString &name);
};

} // namespace swift
