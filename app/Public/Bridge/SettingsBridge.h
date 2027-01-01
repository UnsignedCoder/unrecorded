#pragma once
#include <filesystem>
#include <vector>

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Net/NetworkPolicy.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;
    class Settings;
    class Theme;
    struct EngineOptions;

    /**
     * @brief The settings page's model (plan 7.12), as a QML singleton (`AppSettings`).
     *
     * Every control binds to one key of the engine's Settings store (`settings.json`). Keys are
     * allowlisted with a type, range or choice list (Specs()), so QML and skins can't write
     * arbitrary values: setValue() validates, saves, then applies the change live where the
     * engine supports it (normalisation, crossfade, cache limit, log levels, sync interval). The
     * rest (quality, codec, output device, exclusive mode) is read by main() into EngineOptions
     * at the next start, and `needsRestart(key)` says so.
     *
     * Saving re-reads the file first (Load, Set, Save), because ThemeManager and SkinManager
     * write the same file: nobody's keys get clobbered. All of them run on the GUI thread.
     *
     * @note The Jam server is `jam.server` ("auto" = the faster built-in server, "eu-1", "us-1" or "custom");
     *       with "custom", JamBridge connects to `jam.server_url` (https:// or wss://, ws:// only for localhost).
     * @see docs/ui/QT_UI.md (Settings), ADR-0033
     */
    class SettingsBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(AppSettings)
        QML_SINGLETON

        /** Bumped on every saved change (bindings that call value() read it). */
        Q_PROPERTY(int revision READ GetRevision NOTIFY changed)
        /** Output devices: [{id, name, isDefault}], with a "System default" row first. */
        Q_PROPERTY(QVariantList outputDevices READ GetOutputDevices NOTIFY outputDevicesChanged)
        /** {available, directory, totalBytes, trackCount, downloadCount, limitBytes}. */
        Q_PROPERTY(QVariantMap cacheInfo READ GetCacheInfo NOTIFY cacheChanged)
        /** Folder holding the logs. */
        Q_PROPERTY(QString logsDirectory READ GetLogsDirectory CONSTANT)
        /** App version (CMake project version). */
        Q_PROPERTY(QString appVersion READ GetAppVersion CONSTANT)
        /** True while a diagnostic bundle is being written (9.9). */
        Q_PROPERTY(bool diagnosticsBusy READ IsDiagnosticsBusy NOTIFY diagnosticsBusyChanged)

    public:
        /** @brief One allowlisted key. */
        struct Spec {
            /** Value type. */
            enum class Kind { Bool, Int, String };
            /** Dotted key. */
            const char* Key;
            Kind Type;
            /** Default (and type witness). */
            QVariant Default;
            /** Int range (inclusive). */
            int Min = 0;
            int Max = 0;
            /** Allowed values for choice keys (strings, or ints as text); empty = free within the range/validator. */
            QStringList Choices = {};
            /** Takes effect at the next start. */
            bool bRestart = false;
        };

        /**
         * @param InSettingsFile settings.json (empty = memory only: tests).
         * @param InEngine The engine, or null.
         */
        SettingsBridge(std::filesystem::path InSettingsFile, Engine* InEngine, QObject* Parent = nullptr);
        ~SettingsBridge() override;

        /** QML singleton factory: Paths::GetSettingsFile() and the AppContext engine. */
        static SettingsBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief Every allowlisted key (logs.levels.* is checked separately against the Logger's categories). */
        static const std::vector<Spec>& Specs();
        /** @brief "" if Url is empty or an https:// / wss:// URL with a host and no credentials; else why not. */
        static QString ValidateJamServerUrl(const QString& Url);
        /** @brief Reads the startup-time keys (quality, device, exclusive, cache size, normalisation, crossfade) into Options. */
        static void ApplyToEngineOptions(const Settings& Store, EngineOptions& Options);
        /**
         * @brief v22 network policy (ADR-0342) from the stored keys: `playback.quality` (Wi-Fi),
         *        `network.mobile_quality` ("auto" = same as on Wi-Fi), `network.mobile_prefetch`,
         *        `downloads.wifi_only`, `downloads.quality`. Values must be sanitised already.
         * @param bPhone False (the desktop): downloads keep the engine's Auto quality, as before v22.
         */
        static NetworkPolicySettings NetworkPolicyFrom(const QString& WifiQuality, const QString& MobileQuality, bool bMobilePrefetch, bool bWifiOnly,
                                                       const QString& DownloadQuality, bool bPhone);
        /** @brief True on Android: the phone-only keys (download quality) reach the engine. */
        static bool IsPhoneBuild();
        /** @brief Applies saved per-category log levels (unknown categories and levels are ignored). */
        static void ApplyLogLevels(const Settings& Store);
        /**
         * @brief Applies the saved animation speed and switch (`ui.motion.*`, ADR-0150) to Target.
         *        setValue() applies later changes to Theme::Instance() live.
         */
        static void ApplyToTheme(const Settings& Store, Theme& Target);

        int GetRevision() const { return Revision; }
        QVariantList GetOutputDevices() const { return OutputDevices; }
        QVariantMap GetCacheInfo() const { return CacheInfo; }
        QString GetLogsDirectory() const;
        QString GetAppVersion() const;

        /** @brief The stored value of Key, or its default (invalid QVariant for unknown keys). */
        Q_INVOKABLE QVariant value(const QString& Key) const;
        /**
         * @brief Validates, saves and applies a value.
         * @return "" on success, else a message for the UI (nothing is saved).
         */
        Q_INVOKABLE QString setValue(const QString& Key, const QVariant& Value);
        /** @brief The choices of a choice key, as strings (empty for free keys). */
        Q_INVOKABLE QStringList choices(const QString& Key) const;
        /** @brief True if the key takes effect at the next start. */
        Q_INVOKABLE bool needsRestart(const QString& Key) const;
        /** @brief ValidateJamServerUrl() for QML (live field validation). */
        Q_INVOKABLE QString validateJamServerUrl(const QString& Url) const { return ValidateJamServerUrl(Url); }
        /** @brief The built-in Jam servers: [{id, label, url}] (ADR-0186). */
        Q_INVOKABLE QVariantList jamServers() const;
        /** @brief The Jam server choice in effect: "auto", a built-in id or "custom" (JamServers::EffectiveChoice). */
        Q_INVOKABLE QString jamServerChoice() const;

        /** @brief [{name, level}] for every log category, level as "trace" ... "critical". */
        Q_INVOKABLE QVariantList logCategories() const;
        /** @brief Sets and saves one category's level. @return "" or why not. */
        Q_INVOKABLE QString setLogLevel(const QString& Category, const QString& Level);
        /** @brief Opens the logs folder in Explorer (only that folder; ExternalUrlGuard allows exactly it). */
        Q_INVOKABLE bool openLogsFolder() const;

        /** @brief Enumerates output devices on a worker thread; outputDevicesChanged follows. */
        Q_INVOKABLE void refreshOutputDevices();
        /** @brief Re-reads the cache size and counts. */
        Q_INVOKABLE void refreshCache();
        /** @brief Deletes cached tracks that aren't downloads; toast + cacheChanged follow. */
        Q_INVOKABLE void clearCache();

        /**
         * @brief Writes a redacted diagnostic bundle (DiagnosticBundle, ADR-0055) into Folder on a
         *        worker thread, then copies the zip's path to the clipboard.
         *
         * Versions (app, engine, Qt, Windows), DiagnosticSettingsSummary(), the logs and crash
         * reports, redacted again with the signed-in account's name and handle (read from the
         * engine) and the user profile folder. diagnosticBundleSaved and a toast follow.
         * @param Folder A local folder (from the folder picker); anything else is refused.
         */
        Q_INVOKABLE void saveDiagnosticBundle(const QUrl& Folder);

        /**
         * @brief One "key = value" line per allowlisted setting and log level. Free-text values
         *        that could identify the user (output device id, Jam server, Discord id) show
         *        only as `<set>` or `<empty>`.
         */
        QString DiagnosticSettingsSummary() const;

        bool IsDiagnosticsBusy() const { return bDiagnosticsBusy; }

    signals:
        void changed();
        void outputDevicesChanged();
        void cacheChanged();
        /** diagnosticsBusy changed. */
        void diagnosticsBusyChanged();
        /**
         * A bundle finished.
         * @param ok Written.
         * @param pathOrError The zip's path, or why it failed.
         */
        void diagnosticBundleSaved(bool ok, const QString& pathOrError);
        /** A confirmation or error for the toast area. */
        void toast(const QString& message);

    private:
        /** The spec for Key, or null. */
        static const Spec* Find(const QString& Key);
        /** Load, set, save. False (logged) if the save failed. */
        bool Persist(const QString& Key, const QVariant& Value);
        /** Pushes a live-applicable key to the engine. */
        void ApplyLive(const QString& Key, const QVariant& Value);

        std::filesystem::path SettingsFile;
        Engine* EngineRef = nullptr;
        /** Current values of the allowlisted keys plus logs.levels.* (what value() returns). */
        QVariantMap Values;
        QVariantList OutputDevices;
        QVariantMap CacheInfo;
        int Revision = 0;
        /** A bundle is being written (one at a time). */
        bool bDiagnosticsBusy = false;
    };
} // namespace unsignedhx
