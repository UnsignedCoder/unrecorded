#pragma once
#include <functional>

#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QQmlParserStatus>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/PageModels.h"
#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief The artist page (plan 7.8): header plus its shelves.
     *
     * Set `channelId` and it loads. `header`: name, description, thumbnail, subscribers,
     * monthlyListeners, subscribed, shuffleId, radioId, channelId. Rows are shelves (title,
     * moreBrowseId, moreBrowseParams, cards[], tracks[], kind) in page order; `kind` is
     * "songs" (top songs), "artists" (similar artists) or "cards".
     *
     * `setSubscribed()` applies at once and reverts if the engine reports a failure; signed
     * out it only emits a toast. `shuffle()`/`radio()` play the header's watch playlists.
     *
     * @note Loader and subscriber are injectable for tests.
     */
    class ArtistPageModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString channelId READ GetChannelId WRITE SetChannelId NOTIFY sourceChanged)
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        Q_PROPERTY(QVariantMap header READ GetHeader NOTIFY headerChanged)

    public:
        using LoaderFn = std::function<void(const QString& ChannelId, std::function<void(Result<Artist>)> Done)>;
        using SubscribeFn = std::function<void(const QString& ChannelId, bool bSubscribe, std::function<void(Result<void>)> Done)>;

        explicit ArtistPageModel(QObject* Parent = nullptr);

        QString GetChannelId() const { return ChannelId; }
        void SetChannelId(const QString& Value);
        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }
        QVariantMap GetHeader() const { return Header; }

        /** @brief Loads again. */
        Q_INVOKABLE void reload();
        /** @brief Subscribes or unsubscribes (needs sign-in). */
        Q_INVOKABLE void setSubscribed(bool bSubscribe);
        /** @brief Plays the artist's shuffle mix. */
        Q_INVOKABLE void shuffle();
        /** @brief Plays the artist's radio. */
        Q_INVOKABLE void radio();

        void SetLoader(LoaderFn InLoader) { Loader = std::move(InLoader); }
        void SetSubscriber(SubscribeFn InSubscriber) { Subscriber = std::move(InSubscriber); }
        void SetSignedInCheck(std::function<bool()> InCheck) { SignedIn = std::move(InCheck); }
        /** @brief Shows an artist directly (tests). */
        void Show(const Artist& Value);

    signals:
        void sourceChanged();
        void loadingChanged();
        void headerChanged();
        void toast(const QString& message);

    private:
        void PlayMix(const QString& PlaylistId);

        QString ChannelId;
        bool bLoading = false;
        QString Error;
        QVariantMap Header;
        int Generation = 0;
        LoaderFn Loader;
        SubscribeFn Subscriber;
        /** The loaded artist's subscribe-button params, sent with a subscribe (2.4.5). */
        QString SubscribeParams;
        std::function<bool()> SignedIn;
    };

    /**
     * @brief Charts (plan 7.5): a ShelfPageModel whose page comes from Engine::GetCharts.
     *
     * `country` is an ISO code ("ZZ" = global; empty = YTM's default for the user's region).
     * `countries` ([{name, code}]) and the effective country arrive with each load.
     */
    class ChartsPageModel : public ShelfPageModel, public QQmlParserStatus {
        Q_OBJECT
        QML_ELEMENT
        Q_INTERFACES(QQmlParserStatus)
        Q_PROPERTY(QString country READ GetCountry WRITE SetCountry NOTIFY countryChanged)
        Q_PROPERTY(QString countryName READ GetCountryName NOTIFY countryChanged)
        Q_PROPERTY(QVariantList countries READ GetCountries NOTIFY countryChanged)

    public:
        /** Fetches the charts page for a country code (empty = default). */
        using ChartsFn = std::function<void(const QString& Country, std::function<void(Result<ShelfPage>)> Done)>;

        explicit ChartsPageModel(QObject* Parent = nullptr);

        QString GetCountry() const { return Country; }
        void SetCountry(const QString& Value);
        QString GetCountryName() const;
        QVariantList GetCountries() const { return Countries; }

        /** @brief QQmlParserStatus: nothing before the bindings are set. */
        void classBegin() override {}
        /** @brief QQmlParserStatus: loads once, with the country binding already applied. */
        void componentComplete() override;
        /** @brief Replaces the charts fetch (tests). */
        void SetChartsFetcher(ChartsFn InFetch);

    signals:
        void countryChanged();

    protected:
        /** @brief Takes the picker options and the selected country from the page shown (network or cache). */
        void OnPageShown(const ShelfPage& Page) override;

    private:
        QString Country;
        QVariantList Countries;
        ChartsFn Fetch;
    };
} // namespace unsignedhx
