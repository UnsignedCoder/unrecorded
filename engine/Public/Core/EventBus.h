#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace unsignedhx {
    class EventBus;

    /**
     * @brief RAII handle for an EventBus subscription; unsubscribes when destroyed.
     *
     * Hold it as a member of whatever owns the callback, so the callback can never
     * outlive the object it captures. Move-only.
     */
    class EventSubscription {
    public:
        EventSubscription() = default;
        EventSubscription(std::weak_ptr<EventBus*> InBus, std::string_view InType, std::uint64_t InId)
            : Bus(std::move(InBus)), Type(InType), Id(InId) {}
        ~EventSubscription() { Reset(); }

        EventSubscription(EventSubscription&& Other) noexcept { *this = std::move(Other); }
        EventSubscription& operator=(EventSubscription&& Other) noexcept;
        EventSubscription(const EventSubscription&) = delete;
        EventSubscription& operator=(const EventSubscription&) = delete;

        /** @brief Unsubscribes now (safe to call more than once). */
        void Reset();

    private:
        /** Weak link to the bus. If the bus died first, Reset() becomes a no-op. */
        std::weak_ptr<EventBus*> Bus;
        /** Event type this subscription listens to (EventBus::KeyOf). */
        std::string_view Type;
        /** Listener id within that type's list; 0 = empty handle. */
        std::uint64_t Id = 0;
    };

    /**
     * @brief Typed publish/subscribe hub that decouples engine subsystems from UI adapters.
     *
     * The engine publishes plain structs (PlaybackStateChanged, LibraryUpdated, ...),
     * and the Qt bridge (or web bridge) subscribes without the engine knowing either
     * exists. This is the delegate-driven decoupling pattern.
     *
     * @note Publish() calls listeners synchronously on the publishing thread, which is
     *       often an engine worker. UI adapters must marshal to their own thread (the Qt
     *       bridge uses queued invocations).
     * @warning A listener must not destroy its own EventSubscription from inside the
     *          callback. Publish() works on a snapshot, so that listener may still be
     *          called once more during the same publish.
     */
    class EventBus {
    public:
        EventBus() : SelfToken(std::make_shared<EventBus*>(this)) {}
        EventBus(const EventBus&) = delete;
        EventBus& operator=(const EventBus&) = delete;

        /**
         * @brief Registers a callback for events of type TEvent.
         * @param Callback Invoked with each published TEvent.
         * @return Handle that unsubscribes when destroyed. Keep it alive.
         */
        template <typename TEvent>
        [[nodiscard]] EventSubscription Subscribe(std::function<void(const TEvent&)> Callback) {
            std::scoped_lock Lock(Mutex);
            const std::uint64_t Id = ++NextId;
            auto& Listeners = ListenersByType[KeyOf<TEvent>()];
            Listeners.push_back(Listener{Id, std::make_shared<std::function<void(const void*)>>(
                [Callback = std::move(Callback)](const void* Event) { Callback(*static_cast<const TEvent*>(Event)); })});
            return EventSubscription(SelfToken, KeyOf<TEvent>(), Id);
        }

        /**
         * @brief Delivers Event to every current TEvent subscriber.
         *
         * Iterates over a snapshot taken under the lock, so listeners may subscribe or
         * publish from inside a callback without deadlocking.
         */
        template <typename TEvent>
        void Publish(const TEvent& Event) {
            std::vector<std::shared_ptr<std::function<void(const void*)>>> Snapshot;
            {
                std::scoped_lock Lock(Mutex);
                const auto It = ListenersByType.find(KeyOf<TEvent>());
                if (It == ListenersByType.end()) {
                    return;
                }
                Snapshot.reserve(It->second.size());
                for (const Listener& Entry : It->second) {
                    Snapshot.push_back(Entry.Callback);
                }
            }
            for (const auto& Callback : Snapshot) {
                (*Callback)(&Event);
            }
        }

        /** @brief Number of live subscribers for TEvent (used by tests and diagnostics). */
        template <typename TEvent>
        std::size_t GetSubscriberCount() const {
            std::scoped_lock Lock(Mutex);
            const auto It = ListenersByType.find(KeyOf<TEvent>());
            return It == ListenersByType.end() ? 0 : It->second.size();
        }

    private:
        friend class EventSubscription;

        /**
         * The key of an event type: its name, not its std::type_index. On Android the engine and the
         * UI are two shared libraries, each with its own typeinfo object for the same event, and
         * libc++ compares those by address: a UI subscription would never match an engine publish
         * (ADR-0368). Neither library is ever unloaded, so the name outlives every key.
         */
        template <typename TEvent>
        static std::string_view KeyOf() {
            return typeid(TEvent).name();
        }

        /** Removes one listener; called by EventSubscription::Reset. */
        void Unsubscribe(std::string_view Type, std::uint64_t Id) {
            std::scoped_lock Lock(Mutex);
            const auto It = ListenersByType.find(Type);
            if (It == ListenersByType.end()) {
                return;
            }
            std::erase_if(It->second, [Id](const Listener& Entry) { return Entry.Id == Id; });
        }

        struct Listener {
            std::uint64_t Id;
            std::shared_ptr<std::function<void(const void*)>> Callback;
        };

        /** Guards ListenersByType and NextId. */
        mutable std::mutex Mutex;
        /** Listeners grouped by event type. */
        std::unordered_map<std::string_view, std::vector<Listener>> ListenersByType;
        /** Monotonic id source for listeners. */
        std::uint64_t NextId = 0;
        /** Lifetime token: subscriptions hold a weak_ptr to it, so they know if the bus is gone. */
        std::shared_ptr<EventBus*> SelfToken;
    };

    inline EventSubscription& EventSubscription::operator=(EventSubscription&& Other) noexcept {
        if (this != &Other) {
            Reset();
            Bus = std::move(Other.Bus);
            Type = Other.Type;
            Id = std::exchange(Other.Id, 0);
        }
        return *this;
    }

    inline void EventSubscription::Reset() {
        if (Id == 0) {
            return;
        }
        if (const auto Locked = Bus.lock()) {
            (*Locked)->Unsubscribe(Type, Id);
        }
        Id = 0;
        Bus.reset();
    }
} // namespace unsignedhx
