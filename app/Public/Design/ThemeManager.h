#pragma once
#include <filesystem>

#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Theme;

    /**
     * @brief Built-in and user themes: list, apply, import, edit live, save, delete (plan 6.6).
     *
     * Built-ins: Default Dark, AMOLED, Nord, Catppuccin Mocha (`:/.../resources/themes`). User
     * themes live in `%APPDATA%/.../themes/*.ytmtheme`.
     *
     * Security (doc §5.3): a `.ytmtheme` is untrusted data. Import accepts only files of 64 KB or
     * less that parse as a JSON object. The document goes through Theme's allowlist, and only the
     * **re-serialised, validated tokens** are written to the themes folder, never the original
     * file. Unknown keys, URLs, scripts and paths don't survive the round trip. File names come
     * from a sanitised theme name, never from the input path.
     *
     * The chosen theme persists in settings.json as `ui.theme`.
     */
    class ThemeManager : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON
        /** [{id, name, builtin, colors: {background, surface, accent, textPrimary}}] for pickers. */
        Q_PROPERTY(QVariantList themes READ GetThemes NOTIFY themesChanged)
        /** Id of the applied theme ("builtin:nord", "user:my-theme"), or "edited" after live edits. */
        Q_PROPERTY(QString currentId READ GetCurrentId NOTIFY currentChanged)
        /** Problems from the last import or edit (rejected tokens), for the UI to show. */
        Q_PROPERTY(QStringList problems READ GetProblems NOTIFY problemsChanged)

    public:
        /** @param InThemesDir User themes folder. @param InSettingsFile settings.json (empty = don't persist). */
        ThemeManager(Theme& InTheme, std::filesystem::path InThemesDir, std::filesystem::path InSettingsFile, QObject* Parent = nullptr);
        static ThemeManager* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        QVariantList GetThemes() const;
        QString GetCurrentId() const { return CurrentId; }
        QStringList GetProblems() const { return Problems; }

        /** @brief Applies a theme by id and remembers it. False if the id is unknown. */
        Q_INVOKABLE bool apply(const QString& Id);
        /**
         * @brief Imports a .ytmtheme / .json file (validated, re-serialised) and applies it.
         * @return The new theme id, or empty on failure (see `problems`).
         */
        Q_INVOKABLE QString importTheme(const QUrl& File);
        /** @brief Live edit: one colour token (#RGB/#RRGGBB/#AARRGGBB). False if rejected. */
        Q_INVOKABLE bool setColor(const QString& Token, const QString& Hex);
        /** @brief Saves the current tokens as a user theme. @return Its id, or empty on failure. */
        Q_INVOKABLE QString saveAs(const QString& Name);
        /** @brief Deletes a user theme (built-ins can't be deleted). */
        Q_INVOKABLE bool remove(const QString& Id);
        /** @brief The current tokens as pretty JSON (export/share). */
        Q_INVOKABLE QString exportCurrent() const;
        /** @brief Allowlisted colour token names (editor rows). */
        Q_INVOKABLE QStringList colorTokens() const;
        /** @brief Current value of a colour token as #AARRGGBB/#RRGGBB. */
        Q_INVOKABLE QString colorOf(const QString& Token) const;

        /**
         * @brief The "System colours" theme (ADR-0282): a document from DynamicColourTheme::Build,
         *        listed as `builtin:system` while it is set. Empty hides it again (Android 11, no
         *        dynamic colour, or the desktop). A wallpaper change re-applies it if it is current;
         *        a saved choice of it is restored once it exists.
         * @param Document The generated theme, or an empty object.
         */
        void SetSystemColours(const QJsonObject& Document);

        /** @brief Applies the theme saved in settings (startup). */
        void RestoreSaved();
        /** @brief Sanitised file stem for a theme name ("My Theme!" → "my-theme"). Public for tests. */
        static QString Slug(const QString& Name);

    signals:
        void themesChanged();
        void currentChanged();
        void problemsChanged();

    private:
        /** Loads a theme document by id (built-in resource or user file). */
        bool Document(const QString& Id, QJsonObject& Out) const;
        void SetProblems(QStringList NewProblems);
        void Persist() const;

        Theme& Target;
        std::filesystem::path ThemesDir;
        std::filesystem::path SettingsFile;
        QString CurrentId = QStringLiteral("builtin:default");
        QStringList Problems;
        /** The System colours document (SetSystemColours); empty = not offered. */
        QJsonObject SystemDocument;
    };
} // namespace unsignedhx
