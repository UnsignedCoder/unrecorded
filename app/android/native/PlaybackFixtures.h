#pragma once
// Debug-build playback fixtures for the emulator (ADR-0334). The engine plays real audio only
// from real tracks, and the emulator must never play from YouTube, so debug builds can switch the
// engine to "fixture mode": three short AAC tone tracks made on the device with the platform's
// encoder are sealed into the encrypted audio cache (pinned), their artwork is seeded into the
// thumbnail cache, and the engine runs offline behind a dead proxy. A marker file keeps the mode
// for later processes (a cold media-button start must not find a fixture queue in normal mode).
// Release builds compile the stubs only: Available() is false and nothing else does anything.

#include <memory>
#include <string>
#include <vector>

#include "engine/Public/Api/IAndroidHost.h"
#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx::android::fixtures {

/** True in debug builds (YTM_PLAYBACK_FIXTURES), where fixture mode can be switched on. */
bool Available();
/** The marker in FilesDir is present (and this is a debug build). */
bool IsEnabled(const std::string& FilesDir);
/** Makes and seals the tracks (once), seeds the artwork, writes the marker. Needs the host for the cache key. */
/** bDownloads: the download fixtures instead (only their artwork and marker; the tracks come from DownloadOpener). */
Result<void> Seed(const std::string& FilesDir, std::shared_ptr<IAndroidHost> Host, bool bDownloads = false);
/** The fixture tracks, in queue order. */
std::vector<Track> Tracks();
/** A host that reports no network and a dead proxy (127.0.0.1:9), passing the Keystore through. */
std::shared_ptr<IAndroidHost> WrapOffline(std::shared_ptr<IAndroidHost> Inner);

/** As WrapOffline, but the engine sees the real network state (the download fixtures, ROADMAP 14.7.2). */
std::shared_ptr<IAndroidHost> WrapDeadProxy(std::shared_ptr<IAndroidHost> Inner);
/** The tracks the download fixtures offer (not in the cache until they are downloaded). */
std::vector<Track> DownloadTracks();
/**
 * EngineOptions::DownloadOpener for the download fixtures: tone tracks made on the device, handed
 * out at about 100 KB/s while the device has a network, and a network error while it has none.
 * Empty unless Seed(bDownloads) switched them on.
 */
OfflineDownloader::OpenFn DownloadOpener(std::shared_ptr<IAndroidHost> Host);

} // namespace unsignedhx::android::fixtures
