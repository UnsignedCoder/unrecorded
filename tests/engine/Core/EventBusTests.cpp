#include <gtest/gtest.h>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "engine/Public/Core/EventBus.h"

using namespace unsignedhx;

namespace {
    struct TrackChanged { std::string VideoId; };
    struct VolumeChanged { float Volume; };
} // namespace

TEST(EventBus, DeliversOnlyToMatchingType) {
    EventBus Bus;
    std::vector<std::string> Seen;
    int VolumeEvents = 0;
    auto SubA = Bus.Subscribe<TrackChanged>([&](const TrackChanged& Event) { Seen.push_back(Event.VideoId); });
    auto SubB = Bus.Subscribe<VolumeChanged>([&](const VolumeChanged&) { ++VolumeEvents; });

    Bus.Publish(TrackChanged{"abc"});
    Bus.Publish(TrackChanged{"def"});
    EXPECT_EQ(Seen, (std::vector<std::string>{"abc", "def"}));
    EXPECT_EQ(VolumeEvents, 0);
}

TEST(EventBus, SubscriptionUnsubscribesOnDestruction) {
    EventBus Bus;
    int Calls = 0;
    {
        auto Sub = Bus.Subscribe<TrackChanged>([&](const TrackChanged&) { ++Calls; });
        EXPECT_EQ(Bus.GetSubscriberCount<TrackChanged>(), 1u);
        Bus.Publish(TrackChanged{"x"});
    }
    EXPECT_EQ(Bus.GetSubscriberCount<TrackChanged>(), 0u);
    Bus.Publish(TrackChanged{"y"});
    EXPECT_EQ(Calls, 1);
}

TEST(EventBus, SubscriptionMayOutliveBus) {
    EventSubscription Sub;
    {
        EventBus Bus;
        Sub = Bus.Subscribe<TrackChanged>([](const TrackChanged&) {});
    }
    Sub.Reset(); // must not touch the dead bus
    SUCCEED();
}

TEST(EventBus, ListenerCanPublishReentrantly) {
    EventBus Bus;
    int Volumes = 0;
    auto SubA = Bus.Subscribe<TrackChanged>([&](const TrackChanged&) { Bus.Publish(VolumeChanged{0.5f}); });
    auto SubB = Bus.Subscribe<VolumeChanged>([&](const VolumeChanged&) { ++Volumes; });
    Bus.Publish(TrackChanged{"a"});
    EXPECT_EQ(Volumes, 1);
}

TEST(EventBus, ConcurrentPublishAndSubscribe) {
    EventBus Bus;
    std::atomic<int> Received{0};
    auto Sub = Bus.Subscribe<VolumeChanged>([&](const VolumeChanged&) { Received.fetch_add(1); });

    std::vector<std::jthread> Threads;
    for (int Index = 0; Index < 4; ++Index) {
        Threads.emplace_back([&] {
            for (int Event = 0; Event < 1000; ++Event) {
                Bus.Publish(VolumeChanged{1.0f});
            }
        });
    }
    Threads.emplace_back([&] {
        for (int Churn = 0; Churn < 200; ++Churn) {
            auto Temp = Bus.Subscribe<VolumeChanged>([](const VolumeChanged&) {});
        }
    });
    Threads.clear();
    EXPECT_EQ(Received.load(), 4000);
}
