#pragma once

#include <QAbstractListModel>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <optional>

namespace swift {

/// one word, or a syllable of one, of a word-by-word .lrc
struct LyricSyllable {
    quint32 startTimeMs = 0;
    quint32 endTimeMs = 0;
    QString text;
    /// a space follows: the next syllable starts another word
    bool spaceAfter = false;
};

struct LyricLine {
    quint32 startTimeMs = 0;
    quint32 endTimeMs = 0;
    QString words;
    /// when each word is sung, for lyrics timed word by word; empty otherwise
    QList<LyricSyllable> syllables;
    /// nothing is sung: three dots light up one after another until the
    /// next line
    bool interlude = false;
};

/// spotify's color-lyrics, as the core returns them (SpotifyLyrics.swift)
struct Lyrics {
    QString language;
    QString provider;
    bool synchronized = false;
    /// timed word by word ("enhanced" .lrc: <mm:ss.xx> before each word)
    bool wordSynchronized = false;
    QList<LyricLine> lines;

    static std::optional<Lyrics> fromJson(const QByteArray &json);
    /// an .lrc file's lines: "[01:02.50]words", timed when they carry times,
    /// and word by word when each word carries one too:
    /// "[01:02.50]<01:02.50>some <01:02.90>words <01:03.40>"
    static std::optional<Lyrics> fromLrc(const QString &text);
    /// netease's word-by-word lyrics ("yrc"): "[start,length](start,length,0)word ..."
    static std::optional<Lyrics> fromYrc(const QString &text);
    /// the .lrc kept beside a music file, with the same name
    static std::optional<Lyrics> besideFile(const QString &musicPath);
    /// the .lrc for a song in the lyrics folder (Settings::lyricsFolder):
    /// named for its spotify id, or for its artists (or first artist) and
    /// title either way round, whatever the case and punctuation. of several,
    /// one timed word by word comes first
    static std::optional<Lyrics> inFolder(const QString &folder, const QString &trackId, const QString &artists,
                                          const QString &title);
    /// the name a song's .lrc is copied into the lyrics folder under
    static QString fileNameFor(const QString &artists, const QString &title);
    /// moves lyrics timed against another master of the song (a longer intro,
    /// a different encode) onto `reference`, timed for the one playing, by
    /// how far their shared lines lie apart. left alone when too few lines
    /// are shared or they do not agree on one distance
    void alignTo(const Lyrics &reference);
    /// readies lyrics to be shown: leaves out who wrote and produced the song
    /// ("Writers : ..."), and turns the song's intro, its empty lines and
    /// long gaps between words into interludes
    void tidy();
    /// whether a line names who made the song rather than being sung
    static bool isCredit(const QString &words, bool atStart);
    /// the line playing at `positionMs`, by binary search. -1 before the first
    /// line, and always for unsynchronised lyrics.
    int lineIndex(quint32 positionMs) const;
};

class LyricsModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Lyrics come from the player.")

    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)

public:
    enum Role {
        WordsRole = Qt::UserRole + 1,
        StartTimeMsRole,
        EndTimeMsRole,
        /// the line's words, each a list of {text, startTimeMs, endTimeMs};
        /// empty unless the lyrics are timed word by word
        TimedWordsRole,
        InterludeRole,
    };

    explicit LyricsModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_lines.size()); }
    void setLines(const QList<LyricLine> &lines);
    quint32 startTimeMs(int row) const { return row >= 0 && row < m_lines.size() ? m_lines.at(row).startTimeMs : 0; }

signals:
    void countChanged();

private:
    QList<LyricLine> m_lines;
};

} // namespace swift
