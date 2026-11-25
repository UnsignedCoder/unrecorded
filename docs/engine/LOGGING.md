# Logging

> **When to read this:** adding log statements, a new subsystem (new category), or touching `engine/*/Core/Logger*`.

## Usage

```cpp
#include "engine/Public/Core/LogCategories.h"

YTM_LOG(LogStream, Warning, "itag {} missing for {}", Itag, VideoId);
```

- The format arguments are **not evaluated** when the category would drop the message, so Trace logging in hot (non-real-time) paths is cheap when disabled.
- **Never** log from the audio callback thread.

## Levels

`Trace < Debug < Info < Warning < Error < Critical`. Each category has a runtime `MinimumLevel` and an enabled flag:

```cpp
Logger::GetLogger().SetCategoryLevel("LogStream", LogLevel::Debug);
Logger::GetLogger().SetCategoryEnabled("LogNet", false);
```

## Categories (`engine/Public/Core/LogCategories.h`)

`LogCore, LogNet, LogAuth, LogInnerTube, LogParserDrift (default Warning), LogStream, LogAudio, LogQueue, LogLibrary, LogSearch, LogCache, LogLyrics, LogJam, LogFallback, LogUI`.
To add one, declare it in `LogCategories.h` with `YTM_DECLARE_LOG_CATEGORY` and define it in `LogCategories.cpp` with `YTM_DEFINE_LOG_CATEGORY(Name, DefaultLevel)`.

## Output

- Line format: `[2026-11-25T19:15:55.075Z][INFO ][LogCore] message` (UTC, millisecond precision).
- Console: colour per level (Windows console attributes) plus `OutputDebugString`.
- File: `%LOCALAPPDATA%\ytm-desktop\logs\ytm.log`. The previous session's log rotates to `ytm.1.log` … `ytm.N.log` on startup (N = 5), and mid-session at 8MB. Error and Critical lines are flushed immediately.

## Redaction

`Logger::Redact` runs on every message. It masks cookie pairs (`SAPISID=`, `__Secure-*=`, `LOGIN_INFO=`, `SIDCC=` …), `Authorization:` values, and JSON token fields (`access_token`, `poToken`, `visitorData` …). It's a safety net, not permission: still don't log secrets on purpose. Diagnostic bundles reuse the same function.
