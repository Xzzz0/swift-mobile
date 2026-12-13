#include "playback/Lyrics.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace swift {

namespace {

/// "01:02.5" as milliseconds: a tenth, hundredths or thousandths
quint32 stampMs(const QRegularExpressionMatch &match)
{
    const QString fraction = match.captured(3);
    const quint32 milliseconds = fraction.isEmpty() ? 0
        : quint32(fraction.toUInt() * (fraction.size() == 1 ? 100 : fraction.size() == 2 ? 10 : 1));
    return quint32(match.captured(1).toUInt() * 60'000 + match.captured(2).toUInt() * 1000) + milliseconds;
}

/// the words after a line's own times, split at the times inside them:
/// "<00:01.00>some <00:01.40>words <00:02.00>" (or with [ ] for < >). a part
/// lasts until the next time; the last one, with no time after it, ends
/// at 0 and is given the line's end later
QList<LyricSyllable> timedWords(const QString &body, std::optional<quint32> lineStart)
{
    static const QRegularExpression inner(QStringLiteral(R"([<\[](\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?[>\]])"));
    QList<LyricSyllable> syllables;
    struct Part {
        quint32 startTimeMs;
        QString text;
    };
    QList<Part> parts;
    qsizetype taken = 0;
    std::optional<quint32> current;
    for (auto found = inner.globalMatch(body); found.hasNext();) {
        const auto match = found.next();
        if (current) {
            parts.append({*current, body.mid(taken, match.capturedStart() - taken)});
        } else if (!body.left(match.capturedStart()).trimmed().isEmpty()) {
            // words ahead of the first time start with the line
            if (!lineStart) {
                return {};
            }
            parts.append({*lineStart, body.left(match.capturedStart())});
        }
        current = stampMs(match);
        taken = match.capturedEnd();
    }
    if (!current) {
        return {};
    }
    parts.append({*current, body.mid(taken)});
    // the time after the last word, when there is one, is when it ends
    std::optional<quint32> lastEnd;
    if (parts.last().text.trimmed().isEmpty()) {
        lastEnd = parts.last().startTimeMs;
        parts.removeLast();
    }
    for (qsizetype index = 0; index < parts.size(); ++index) {
        const Part &part = parts.at(index);
        const quint32 end = index + 1 < parts.size() ? parts.at(index + 1).startTimeMs : lastEnd.value_or(0);
        // a space ahead of a part ends the word before it
        if (!part.text.isEmpty() && part.text.front().isSpace() && !syllables.isEmpty()) {
            syllables.last().spaceAfter = true;
        }
        // several words under one time share its length evenly
        const QStringList words = part.text.split(QRegularExpression(QStringLiteral(R"(\s+)")), Qt::SkipEmptyParts);
        for (qsizetype word = 0; word < words.size(); ++word) {
            LyricSyllable syllable;
            syllable.text = words.at(word);
            if (end > part.startTimeMs) {
                const quint32 length = end - part.startTimeMs;
                syllable.startTimeMs = part.startTimeMs + quint32(length * word / words.size());
                syllable.endTimeMs = part.startTimeMs + quint32(length * (word + 1) / words.size());
            } else {
                // no end known yet: shared out once the line's is
                syllable.startTimeMs = part.startTimeMs;
                syllable.endTimeMs = 0;
            }
            syllable.spaceAfter = word + 1 < words.size() || (!part.text.isEmpty() && part.text.back().isSpace());
            syllables.append(syllable);
        }
    }
    if (!syllables.isEmpty()) {
        syllables.last().spaceAfter = false;
    }
    return syllables;
}

QString wordsOf(const QList<LyricSyllable> &syllables)
{
    QString words;
    for (const LyricSyllable &syllable : syllables) {
        words += syllable.text;
        if (syllable.spaceAfter) {
            words += u' ';
        }
    }
    return words;
}

} // namespace

std::optional<Lyrics> Lyrics::fromLrc(const QString &text)
{
    // [mm:ss], [mm:ss.xx] or [mm:ss.xxx], one or more ahead of the words
    static const QRegularExpression stamp(QStringLiteral(R"(^\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\])"));
    // [ar:...], [ti:...] and the like say who and what, and are not sung
    static const QRegularExpression tag(QStringLiteral(R"(^\[[a-zA-Z#]+:.*\]\s*$)"));

    Lyrics lyrics;
    lyrics.provider = QStringLiteral("LRC file");
    QList<LyricLine> timed;
    QList<LyricLine> plain;
    for (QString line : text.split(u'\n')) {
        line = line.trimmed();
        QList<quint32> starts;
        for (auto match = stamp.match(line); match.hasMatch(); match = stamp.match(line)) {
            starts.append(stampMs(match));
            line = line.mid(match.capturedLength()).trimmed();
        }
        QList<LyricSyllable> syllables =
            timedWords(line, starts.isEmpty() ? std::nullopt : std::optional<quint32>(starts.first()));
        if (!syllables.isEmpty()) {
            line = wordsOf(syllables);
            if (starts.isEmpty()) {
                // timed word by word with no time of the line's own
                starts.append(syllables.first().startTimeMs);
            }
        }
        if (!starts.isEmpty()) {
            for (const quint32 start : starts) {
                LyricLine timedLine {start, 0, line, syllables};
                // a line sung more than once has its words' times again,
                // moved along with it
                const qint64 shift = syllables.isEmpty() ? 0 : qint64(start) - qint64(starts.first());
                for (LyricSyllable &syllable : timedLine.syllables) {
                    syllable.startTimeMs = quint32(std::max<qint64>(0, syllable.startTimeMs + shift));
                    if (syllable.endTimeMs > 0) {
                        syllable.endTimeMs = quint32(std::max<qint64>(0, syllable.endTimeMs + shift));
                    }
                }
                timed.append(timedLine);
            }
        } else if (!line.isEmpty() && !tag.match(line).hasMatch()) {
            plain.append({0, 0, line, {}});
        }
    }
    if (!timed.isEmpty()) {
        std::stable_sort(timed.begin(), timed.end(),
                         [](const LyricLine &a, const LyricLine &b) { return a.startTimeMs < b.startTimeMs; });
        for (qsizetype index = 0; index < timed.size(); ++index) {
            LyricLine &line = timed[index];
            line.endTimeMs = index + 1 < timed.size() ? timed.at(index + 1).startTimeMs : line.startTimeMs + 5000;
            if (line.syllables.isEmpty()) {
                continue;
            }
            lyrics.wordSynchronized = true;
            // the last words, with no end of their own, are held to the next
            // line, but no longer than words are held, and share that evenly
            qsizetype untimed = 0;
            while (untimed < line.syllables.size()
                   && line.syllables.at(line.syllables.size() - 1 - untimed).endTimeMs == 0) {
                ++untimed;
            }
            if (untimed > 0) {
                const qsizetype first = line.syllables.size() - untimed;
                const quint32 start = line.syllables.at(first).startTimeMs;
                const quint32 end = std::max(start, std::min(line.endTimeMs, start + std::max<quint32>(1500, 600 * quint32(untimed))));
                for (qsizetype index = 0; index < untimed; ++index) {
                    LyricSyllable &syllable = line.syllables[first + index];
                    syllable.startTimeMs = start + quint32((end - start) * index / untimed);
                    syllable.endTimeMs = start + quint32((end - start) * (index + 1) / untimed);
                }
            }
            for (LyricSyllable &syllable : line.syllables) {
                syllable.endTimeMs = std::max(syllable.endTimeMs, syllable.startTimeMs);
            }
        }
        lyrics.synchronized = true;
        lyrics.lines = timed;
    } else {
        lyrics.lines = plain;
    }
    if (lyrics.lines.isEmpty()) {
        return std::nullopt;
    }
    return lyrics;
}

std::optional<Lyrics> Lyrics::fromYrc(const QString &text)
{
    static const QRegularExpression lineStamp(QStringLiteral(R"(^\[(\d+),(\d+)\])"));
    static const QRegularExpression wordStamp(QStringLiteral(R"(\((\d+),(\d+),-?\d+\))"));

    Lyrics lyrics;
    lyrics.provider = QStringLiteral("NetEase");
    for (const QString &raw : text.split(u'\n')) {
        const QString line = raw.trimmed();
        const auto stamp = lineStamp.match(line);
        if (!stamp.hasMatch()) {
            continue;
        }
        LyricLine lyricLine;
        lyricLine.startTimeMs = stamp.captured(1).toUInt();
        const QString body = line.mid(stamp.capturedLength());
        QList<QRegularExpressionMatch> stamps;
        for (auto found = wordStamp.globalMatch(body); found.hasNext();) {
            stamps.append(found.next());
        }
        for (qsizetype index = 0; index < stamps.size(); ++index) {
            const auto &match = stamps.at(index);
            const qsizetype until = index + 1 < stamps.size() ? stamps.at(index + 1).capturedStart() : body.size();
            const QString piece = body.mid(match.capturedEnd(), until - match.capturedEnd());
            if (!piece.isEmpty() && piece.front().isSpace() && !lyricLine.syllables.isEmpty()) {
                lyricLine.syllables.last().spaceAfter = true;
            }
            const QString word = piece.trimmed();
            if (word.isEmpty()) {
                continue;
            }
            // netease times english a word at a time but now and then leaves
            // out the space between two: "how(..)to"
            if (!lyricLine.syllables.isEmpty() && !lyricLine.syllables.last().spaceAfter) {
                const QChar before = lyricLine.syllables.last().text.back();
                const QChar after = word.front();
                // plain a-z alone: "Gy(..)ö(..)ngy" is one word split at its accents
                if (before.isLetter() && after.isLetter() && before.unicode() < 128 && after.unicode() < 128) {
                    lyricLine.syllables.last().spaceAfter = true;
                }
            }
            const quint32 start = match.captured(1).toUInt();
            lyricLine.syllables.append({start, start + match.captured(2).toUInt(), word, piece.back().isSpace()});
        }
        if (lyricLine.syllables.isEmpty()) {
            continue;
        }
        lyricLine.syllables.last().spaceAfter = false;
        lyricLine.words = wordsOf(lyricLine.syllables);
        lyrics.lines.append(lyricLine);
    }
    if (lyrics.lines.isEmpty()) {
        return std::nullopt;
    }
    std::stable_sort(lyrics.lines.begin(), lyrics.lines.end(),
                     [](const LyricLine &a, const LyricLine &b) { return a.startTimeMs < b.startTimeMs; });
    for (qsizetype index = 0; index < lyrics.lines.size(); ++index) {
        LyricLine &line = lyrics.lines[index];
        line.endTimeMs = index + 1 < lyrics.lines.size() ? lyrics.lines.at(index + 1).startTimeMs
                                                         : line.syllables.last().endTimeMs + 1000;
    }
    lyrics.synchronized = true;
    lyrics.wordSynchronized = true;
    return lyrics;
}

std::optional<Lyrics> Lyrics::besideFile(const QString &musicPath)
{
    const QFileInfo music(musicPath);
    // "song.mp3" goes with "song.lrc". named outright rather than matched by
    // a pattern: a name like "Injury [HQ]" is a pattern of its own
    for (const char *suffix : {".lrc", ".LRC", ".Lrc"}) {
        QFile file(music.dir().filePath(music.completeBaseName() + QLatin1StringView(suffix)));
        if (file.exists() && file.size() < 512 * 1024 && file.open(QIODevice::ReadOnly)) {
            return fromLrc(QString::fromUtf8(file.readAll()));
        }
    }
    return std::nullopt;
}

namespace {

/// letters and digits alone, in lower case: "AC/DC - T.N.T." is "acdctnt"
QString lyricsKey(const QString &name)
{
    QString key;
    key.reserve(name.size());
    for (const QChar character : name) {
        if (character.isLetterOrNumber()) {
            key.append(character.toLower());
        }
    }
    return key;
}

std::optional<Lyrics> readLrc(const QString &path)
{
    QFile file(path);
    if (file.size() < 512 * 1024 && file.open(QIODevice::ReadOnly)) {
        return Lyrics::fromLrc(QString::fromUtf8(file.readAll()));
    }
    return std::nullopt;
}

} // namespace

std::optional<Lyrics> Lyrics::inFolder(const QString &folder, const QString &trackId, const QString &artists,
                                       const QString &title)
{
    if (folder.isEmpty() || title.isEmpty() || !QFileInfo(folder).isDir()) {
        return std::nullopt;
    }
    // a name may be marked as the word-by-word one: "Song (word).lrc" goes
    // with "Song.lrc"
    static const QStringList marks {QStringLiteral("wordbyword"), QStringLiteral("wordsynced"),
                                    QStringLiteral("enhanced"), QStringLiteral("karaoke"), QStringLiteral("elrc"),
                                    QStringLiteral("words"), QStringLiteral("word"), QStringLiteral("wbw")};
    QHash<QString, QStringList> files;
    QDirIterator found(folder, {QStringLiteral("*.lrc"), QStringLiteral("*.LRC"), QStringLiteral("*.Lrc")},
                       QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
    while (found.hasNext()) {
        const QFileInfo file = found.nextFileInfo();
        const QString key = lyricsKey(file.completeBaseName());
        files[key].append(file.filePath());
        for (const QString &mark : marks) {
            if (key.size() > mark.size() && key.endsWith(mark)) {
                files[key.chopped(mark.size())].append(file.filePath());
                break;
            }
        }
    }
    const QString firstArtist = artists.section(u',', 0, 0);
    // not the title alone: another artist's song of that name has other words
    std::optional<Lyrics> byLine;
    for (const QString &name : {trackId, artists + title, firstArtist + title, title + artists, title + firstArtist}) {
        const QString key = lyricsKey(name);
        if (key.isEmpty() || !files.contains(key)) {
            continue;
        }
        QStringList paths = files.value(key);
        // the folder's own order says nothing; the name's does
        paths.sort();
        for (const QString &path : paths) {
            auto lyrics = readLrc(path);
            if (lyrics && lyrics->wordSynchronized) {
                return lyrics;
            }
            if (lyrics && !byLine) {
                byLine = std::move(lyrics);
            }
        }
    }
    return byLine;
}

void Lyrics::alignTo(const Lyrics &reference)
{
    // lines shorter than this ("yeah", "oh") repeat too freely to pair up
    constexpr qsizetype kShortestKey = 6;
    constexpr qsizetype kFewestPairs = 4;
    // people stamp lines a little ahead of the first word, so a smaller
    // distance says nothing about the master
    constexpr qint64 kSmallestShiftMs = 300;
    // the lookup takes recordings within 4 s of the length: anything much
    // beyond that is lines paired wrongly
    constexpr qint64 kLargestShiftMs = 6000;
    constexpr qint64 kAgreementMs = 1000;

    struct Keyed {
        qint64 startMs;
        QString key;
    };
    const auto keyed = [](const Lyrics &lyrics) {
        QList<Keyed> result;
        for (const LyricLine &line : lyrics.lines) {
            QString key = lyricsKey(line.words);
            if (!line.interlude && key.size() >= kShortestKey) {
                result.append({qint64(line.startTimeMs), std::move(key)});
            }
        }
        return result;
    };
    if (!reference.synchronized || !synchronized) {
        return;
    }
    const QList<Keyed> ours = keyed(*this);
    const QList<Keyed> theirs = keyed(reference);
    if (ours.size() < kFewestPairs || theirs.size() < kFewestPairs) {
        return;
    }

    // the lines they share, in order: a chorus pairs with its own repeat
    // rather than with the first one of the same words
    const qsizetype width = theirs.size() + 1;
    std::vector<int> longest(size_t((ours.size() + 1) * width), 0);
    const auto cell = [&](qsizetype our, qsizetype their) -> int & { return longest[size_t(our * width + their)]; };
    for (qsizetype our = ours.size() - 1; our >= 0; --our) {
        for (qsizetype their = theirs.size() - 1; their >= 0; --their) {
            cell(our, their) = ours.at(our).key == theirs.at(their).key
                ? cell(our + 1, their + 1) + 1
                : std::max(cell(our + 1, their), cell(our, their + 1));
        }
    }
    QList<qint64> distances;
    for (qsizetype our = 0, their = 0; our < ours.size() && their < theirs.size();) {
        if (ours.at(our).key == theirs.at(their).key) {
            distances.append(theirs.at(their).startMs - ours.at(our).startMs);
            ++our;
            ++their;
        } else if (cell(our + 1, their) >= cell(our, their + 1)) {
            ++our;
        } else {
            ++their;
        }
    }
    if (distances.size() < kFewestPairs) {
        return;
    }

    std::sort(distances.begin(), distances.end());
    const qint64 shift = distances.at(distances.size() / 2);
    const auto agreeing = std::count_if(distances.cbegin(), distances.cend(), [shift](qint64 distance) {
        return std::abs(distance - shift) <= kAgreementMs;
    });
    if (std::abs(shift) < kSmallestShiftMs || std::abs(shift) > kLargestShiftMs
        || agreeing * 10 < distances.size() * 6) {
        return;
    }

    const auto moved = [shift](quint32 timeMs) { return quint32(std::max<qint64>(0, qint64(timeMs) + shift)); };
    for (LyricLine &line : lines) {
        line.startTimeMs = moved(line.startTimeMs);
        line.endTimeMs = moved(line.endTimeMs);
        for (LyricSyllable &syllable : line.syllables) {
            syllable.startTimeMs = moved(syllable.startTimeMs);
            syllable.endTimeMs = moved(syllable.endTimeMs);
        }
    }
}

QString Lyrics::fileNameFor(const QString &artists, const QString &title)
{
    // what no file system takes in a name
    static const QRegularExpression forbidden(QStringLiteral(R"([/\\:*?"<>|\x00-\x1f])"));
    QString name = (artists.isEmpty() ? title : artists + QStringLiteral(" - ") + title);
    name.replace(forbidden, QStringLiteral("_"));
    name = name.trimmed();
    return (name.isEmpty() ? QStringLiteral("lyrics") : name.left(200)) + QStringLiteral(".lrc");
}

std::optional<Lyrics> Lyrics::fromJson(const QByteArray &json)
{
    QJsonParseError error;
    const QJsonObject object = QJsonDocument::fromJson(json, &error).object();
    if (error.error != QJsonParseError::NoError || !object.contains(QStringLiteral("lines"))) {
        return std::nullopt;
    }
    Lyrics lyrics;
    lyrics.language = object.value(QStringLiteral("language")).toString();
    lyrics.provider = object.value(QStringLiteral("provider")).toString();
    lyrics.synchronized = object.value(QStringLiteral("syncType")).toString() == QLatin1StringView("lineSynced");
    for (const QJsonValue &value : object.value(QStringLiteral("lines")).toArray()) {
        const QJsonObject line = value.toObject();
        lyrics.lines.append({
            quint32(line.value(QStringLiteral("startTimeMs")).toDouble()),
            quint32(line.value(QStringLiteral("endTimeMs")).toDouble()),
            line.value(QStringLiteral("words")).toString(),
        });
    }
    // spotify gives synced lines no end, so each lasts until the next one
    // starts and the last for a few seconds
    for (qsizetype index = 0; index < lyrics.lines.size(); ++index) {
        LyricLine &line = lyrics.lines[index];
        if (line.endTimeMs <= line.startTimeMs) {
            line.endTimeMs = index + 1 < lyrics.lines.size() ? lyrics.lines.at(index + 1).startTimeMs
                                                             : line.startTimeMs + 5000;
        }
    }
    return lyrics;
}

bool Lyrics::isCredit(const QString &words, bool atStart)
{
    // "Writers : ...", "作词：..." - a short label, then a colon
    static const QRegularExpression labelled(QStringLiteral(R"(^\s*([^:：]{1,32}?)\s*([:：])\s*\S)"));
    static const QRegularExpression known(QStringLiteral(
        R"(^(writ(er|ers|ten by|ten)|lyric(s|ist|ists)?( by)?|compos(er|ers|ed by|ition)|music( by)?|)"
        R"(produc(er|ers|ed by|tion)|co-?producers?|executive producers?|arrange(r|rs|d by|ment)|)"
        R"(mix(ing|ed by|er)?( engineers?)?|master(ing|ed by)?( engineers?)?|engineers?|engineered by|)"
        R"(record(ed by|ing|ing engineers?)|vocals?( producers?| by)?|background vocals?|backing vocals?|)"
        R"(programm(ing|ed by)|samples?|interpolates?|contains (a )?samples?( of)?|publish(er|ers|ed by|ing)|)"
        R"(label|a&r|additional .*|guitars?|bass|drums|keys|keyboards?|piano|strings|synths?|horns?|)"
        R"(op|sp|isrc|作词|作曲|编曲|制作人|制作|监制|混音|母带|和声|录音|吉他|贝斯|鼓|键盘|弦乐|出品|发行|企划|)"
        R"(统筹|原唱|演唱|版权|封面|特别鸣谢|词|曲)$)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = labelled.match(words);
    if (!match.hasMatch()) {
        return false;
    }
    if (known.match(match.captured(1).trimmed()).hasMatch()) {
        return true;
    }
    // ahead of the first sung line, " : " or a wide colon say credits too;
    // a sung "Listen: ..." has neither
    return atStart && (match.captured(2) == QStringLiteral("：") || words.contains(QStringLiteral(" : ")));
}

namespace {

constexpr quint32 kShortestInterludeMs = 4000;

bool isEmptyWords(const QString &words)
{
    const QString trimmed = words.trimmed();
    return trimmed.isEmpty() || trimmed == QStringLiteral("♪") || trimmed == QStringLiteral("♫")
        || trimmed == QStringLiteral("...") || trimmed == QStringLiteral("…");
}

LyricLine interlude(quint32 start, quint32 end)
{
    LyricLine line;
    line.startTimeMs = start;
    line.endTimeMs = end;
    line.interlude = true;
    return line;
}

} // namespace

void Lyrics::tidy()
{
    // credits ahead of the words, and those named anywhere
    QList<LyricLine> kept;
    bool atStart = true;
    // what a credit goes on to name on a line of its own: "Song（1969）—Band"
    static const QRegularExpression creditGoesOn(QStringLiteral(R"([—/]|[（(]\d{4}[)）])"));
    bool afterCredit = false;
    for (const LyricLine &line : std::as_const(lines)) {
        if (isCredit(line.words, atStart) || (atStart && afterCredit && creditGoesOn.match(line.words).hasMatch())) {
            afterCredit = true;
            continue;
        }
        afterCredit = false;
        if (!isEmptyWords(line.words)) {
            atStart = false;
        }
        kept.append(line);
    }
    if (!synchronized) {
        lines = kept;
        return;
    }
    QList<LyricLine> shown;
    // the intro, before the first word
    const auto firstSung = std::find_if(kept.cbegin(), kept.cend(),
                                        [](const LyricLine &line) { return !isEmptyWords(line.words); });
    if (firstSung != kept.cend()) {
        const quint32 firstStart = firstSung->syllables.isEmpty() ? firstSung->startTimeMs
                                                                  : firstSung->syllables.first().startTimeMs;
        if (firstStart >= kShortestInterludeMs) {
            shown.append(interlude(0, firstStart));
        }
    }
    for (qsizetype index = 0; index < kept.size(); ++index) {
        LyricLine line = kept.at(index);
        const quint32 nextStart = index + 1 < kept.size() ? kept.at(index + 1).startTimeMs : line.endTimeMs;
        if (isEmptyWords(line.words)) {
            // several empty lines in a row are one break, to the next words
            qsizetype next = index + 1;
            while (next < kept.size() && isEmptyWords(kept.at(next).words)) {
                ++next;
            }
            const quint32 wordsAgain = next < kept.size() ? kept.at(next).startTimeMs : line.endTimeMs;
            // before the first word the intro has it; after, a short break
            // is left to the line before
            if (!shown.isEmpty() && !shown.last().interlude && wordsAgain > line.startTimeMs
                && wordsAgain - line.startTimeMs >= kShortestInterludeMs / 2) {
                shown.append(interlude(line.startTimeMs, wordsAgain));
            }
            continue;
        }
        shown.append(line);
        // words timed one by one say when the singing stops
        if (!line.syllables.isEmpty() && index + 1 < kept.size()) {
            const quint32 sungUntil = line.syllables.last().endTimeMs;
            if (nextStart > sungUntil && nextStart - sungUntil >= kShortestInterludeMs
                && !isEmptyWords(kept.at(index + 1).words)) {
                shown.last().endTimeMs = sungUntil;
                shown.append(interlude(sungUntil, nextStart));
            }
        }
    }
    lines = shown;
}

int Lyrics::lineIndex(quint32 positionMs) const
{
    if (!synchronized || lines.isEmpty()) {
        return -1;
    }
    qsizetype lower = 0;
    qsizetype upper = lines.size();
    while (lower < upper) {
        const qsizetype middle = lower + (upper - lower) / 2;
        if (lines.at(middle).startTimeMs <= positionMs) {
            lower = middle + 1;
        } else {
            upper = middle;
        }
    }
    return int(lower) - 1;
}

LyricsModel::LyricsModel(QObject *parent)
    : QAbstractListModel(parent)
{
}

int LyricsModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_lines.size());
}

QVariant LyricsModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_lines.size()) {
        return {};
    }
    const LyricLine &line = m_lines.at(index.row());
    switch (role) {
    case WordsRole: return line.words;
    case StartTimeMsRole: return line.startTimeMs;
    case EndTimeMsRole: return line.endTimeMs;
    case InterludeRole: return line.interlude;
    case TimedWordsRole: {
        QVariantList words;
        QVariantList word;
        for (const LyricSyllable &syllable : line.syllables) {
            word.append(QVariantMap {{QStringLiteral("text"), syllable.text},
                                     {QStringLiteral("startTimeMs"), syllable.startTimeMs},
                                     {QStringLiteral("endTimeMs"), syllable.endTimeMs}});
            if (syllable.spaceAfter) {
                words.append(QVariant(word));
                word.clear();
            }
        }
        if (!word.isEmpty()) {
            words.append(QVariant(word));
        }
        return words;
    }
    default: return {};
    }
}

QHash<int, QByteArray> LyricsModel::roleNames() const
{
    return {{WordsRole, "words"}, {StartTimeMsRole, "startTimeMs"}, {EndTimeMsRole, "endTimeMs"}, {TimedWordsRole, "timedWords"}, {InterludeRole, "interlude"}};
}

void LyricsModel::setLines(const QList<LyricLine> &lines)
{
    beginResetModel();
    m_lines = lines;
    endResetModel();
    emit countChanged();
}

} // namespace swift
