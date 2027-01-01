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
#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx::android::fixtures {

/** True in debug builds (YTM_PLAYBACK_FIXTURES), where fixture mode can be switched on. */
bool Available();
/** The marker in FilesDir is present (and this is a debug build). */
bool IsEnabled(const std::string& FilesDir);
/** Makes and seals the tracks (once), seeds the artwork, writes the marker. Needs the host for the cache key. */
Result<void> Seed(const std::string& FilesDir, std::shared_ptr<IAndroidHost> Host);
/** The fixture tracks, in queue order. */
std::vector<Track> Tracks();
/** A host that reports no network and a dead proxy (127.0.0.1:9), passing the Keystore through. */
std::shared_ptr<IAndroidHost> WrapOffline(std::shared_ptr<IAndroidHost> Inner);

} // namespace unsignedhx::android::fixtures
