#pragma once
#include "engine/Public/Core/Logger.h"

/**
 * Central list of engine log categories, one per subsystem (the FG_Logging.h pattern).
 *
 * Add a new category here (and define it in LogCategories.cpp) when a new subsystem
 * gets its own concerns, rather than logging through LogCore.
 *
 * @see docs/engine/LOGGING.md
 */
YTM_DECLARE_LOG_CATEGORY(LogCore);        ///< Startup, settings, threading, paths
YTM_DECLARE_LOG_CATEGORY(LogNet);         ///< HTTP transport
YTM_DECLARE_LOG_CATEGORY(LogAuth);        ///< Login, cookies, account switching
YTM_DECLARE_LOG_CATEGORY(LogInnerTube);   ///< InnerTube requests and responses
YTM_DECLARE_LOG_CATEGORY(LogParserDrift); ///< Expected JSON paths missing: early warning that YTM changed
YTM_DECLARE_LOG_CATEGORY(LogStream);      ///< Stream resolution: cipher, n-param, PoToken
YTM_DECLARE_LOG_CATEGORY(LogAudio);       ///< Fetch, decode, output, player state
YTM_DECLARE_LOG_CATEGORY(LogQueue);       ///< Queue and radio
YTM_DECLARE_LOG_CATEGORY(LogLibrary);     ///< Library sync and cache manager
YTM_DECLARE_LOG_CATEGORY(LogSearch);      ///< Local search engine
YTM_DECLARE_LOG_CATEGORY(LogCache);       ///< Audio/thumbnail/lyrics caches, encryption
YTM_DECLARE_LOG_CATEGORY(LogLyrics);      ///< Lyrics providers and sync
YTM_DECLARE_LOG_CATEGORY(LogJam);         ///< The Jam client
YTM_DECLARE_LOG_CATEGORY(LogConnect);     ///< Unrecorded Connect: groups, pairing (never codes or secrets), presence, transfers
YTM_DECLARE_LOG_CATEGORY(LogFallback);    ///< WebView2 fallback player and login window
YTM_DECLARE_LOG_CATEGORY(LogUI);          ///< UI adapters (Qt bridge / web bridge)
YTM_DECLARE_LOG_CATEGORY(LogPlatform);    ///< Windows integration: SMTC, tray, taskbar, hotkeys, links, Discord
YTM_DECLARE_LOG_CATEGORY(LogUpdate);      ///< Update check against GitHub Releases (notify only)
YTM_DECLARE_LOG_CATEGORY(LogAssistant);   ///< Built-in AI assistant: provider requests (method and host only), caps, consent
YTM_DECLARE_LOG_CATEGORY(LogMcp);        ///< MCP server, AI tools, ConsentGate, pairing (method and tool names only, never arguments)
YTM_DECLARE_LOG_CATEGORY(LogStats);      ///< StatsService (listening statistics)
YTM_DECLARE_LOG_CATEGORY(LogMigration);  ///< Spotify migration and two-way sync (method and host only; never tokens or codes)
