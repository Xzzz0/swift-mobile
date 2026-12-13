#pragma once

#include <QString>
#include <QUrl>

namespace swift::paths {

/// $XDG_DATA_HOME/Swift, created on first use: what the app keeps of the
/// person's, such as their local playlists.
QString dataDirectory();
/// $XDG_CACHE_HOME/Swift, for artwork and other things safe to delete.
QString cacheDirectory();
/// where what a file or folder dialog gave can be read. android's give
/// documents rather than files: one in the shared storage is read where it is
/// when the app may, any other file is copied into `keepIn`, or somewhere safe
/// to delete without one. empty when it can not be read at all.
QString pickedFile(const QUrl &picked, const QString &keepIn = {});
/// moves what the app kept while it was still called Swiftify (settings, data
/// and cache) to its Swift places, once: only where nothing is there yet.
void migrateFromSwiftify();

} // namespace swift::paths
