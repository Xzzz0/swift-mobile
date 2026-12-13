#pragma once

#include <QDateTime>
#include <QHash>
#include <QString>
#include <QCoroTask>

#include <optional>

namespace swift {

/// a saved login. the json the apple apps keep in their keychain, and more
/// that they ignore.
struct StoredCredentials {
    QString clientId;
    /// spotify rotates it on every refresh and revokes it if an old one is
    /// used again, so it is spent as rarely as possible
    QString refreshToken;
    /// 0 when an old build saved it without one
    int authorizationVersion = 0;
    /// playback only: librespot's own login for the session (its reusable
    /// credentials), which reconnects spending no refresh token at all
    QString playbackLogin;
    /// the access token last issued and when it runs out: a launch inside
    /// its hour uses it instead of spending the refresh token
    QString accessToken;
    QDateTime accessTokenExpiration;
    /// jellyfin only: the server's address and who signed in. its access
    /// token lasts until the server revokes it; the password is never kept
    QString server;
    QString userId;
    QString userName;

    QByteArray toJson() const;
    static std::optional<StoredCredentials> fromJson(const QByteArray &json);
};

/// where the two spotify refresh tokens and the jellyfin token live. throws SpotifyError when the store
/// itself fails; a login that was never saved is nullopt.
class CredentialStore {
public:
    enum class Account { Playback, Library, Jellyfin };

    virtual ~CredentialStore() = default;
    virtual QCoro::Task<std::optional<StoredCredentials>> load(Account account) = 0;
    virtual QCoro::Task<> save(Account account, StoredCredentials credentials) = 0;
    virtual QCoro::Task<> remove(Account account) = 0;
    /// both spotify logins. jellyfin's is not spotify's to forget
    QCoro::Task<> removeAll();

    /// the keychain item names the apple apps use. a development build on a mac
    /// would otherwise share (and rotate) the swift app's own login.
    static QString service()
    {
#ifdef Q_OS_MACOS
        return QStringLiteral("dev.addenator.Swift.spotify.qt-development");
#else
        return QStringLiteral("dev.addenator.Swift.spotify");
#endif
    }
    /// where the logins were kept while the app was called Swiftify; read
    /// once and moved over when nothing is saved under service() yet.
    static QString legacyService()
    {
#ifdef Q_OS_MACOS
        return QStringLiteral("dev.addenator.Swiftify.spotify.qt-development");
#else
        return QStringLiteral("dev.addenator.Swiftify.spotify");
#endif
    }
    static QString accountName(Account account);
};

#ifndef Q_OS_ANDROID
/// the secret service (gnome keyring, kwallet, keepassxc) through qtkeychain.
class KeychainCredentialStore : public CredentialStore {
public:
    QCoro::Task<std::optional<StoredCredentials>> load(Account account) override;
    QCoro::Task<> save(Account account, StoredCredentials credentials) override;
    QCoro::Task<> remove(Account account) override;
};
#endif

/// a file for each login, in a folder only this app can read: android, where
/// every app has one of its own (and it is left out of backups)
class FileCredentialStore : public CredentialStore {
public:
    explicit FileCredentialStore(const QString &directory) : m_directory(directory) {}
    QCoro::Task<std::optional<StoredCredentials>> load(Account account) override;
    QCoro::Task<> save(Account account, StoredCredentials credentials) override;
    QCoro::Task<> remove(Account account) override;

private:
    QString path(Account account) const;

    QString m_directory;
};

/// kept in memory, for tests.
class MemoryCredentialStore : public CredentialStore {
public:
    QCoro::Task<std::optional<StoredCredentials>> load(Account account) override;
    QCoro::Task<> save(Account account, StoredCredentials credentials) override;
    QCoro::Task<> remove(Account account) override;

    QHash<Account, StoredCredentials> items;
};

} // namespace swift
