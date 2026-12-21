#pragma once

#include "core/SpotifyAppCore.h"

namespace swift {

/// the spotify app through SpotifyApp.java
class AndroidSpotifyAppRemote final : public SpotifyAppRemote {
public:
    /// what the app says goes to `core`, once it is made
    static void listenWith(SpotifyAppCore *core);

    void connect(const QString &clientId, const QString &redirectUri) override;
    void disconnect() override;
    void play(const QString &uri) override;
    void pause() override;
    void resume() override;
    void seek(qint64 positionMs) override;
    void skip(bool forward) override;
    bool installed() const override;
    QString packageName() const override;
    QString fingerprint() const override;
};

} // namespace swift
