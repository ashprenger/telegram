// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Timed objects and timed containers (timed_object, timed_container) on Boost.Asio.

#ifndef ASHPRENGER_TIMED_HPP
#define ASHPRENGER_TIMED_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstdio>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <boost/asio.hpp>

namespace ashprenger {

    namespace asio = boost::asio;
    using namespace std::chrono_literals;

    // T7: who owns the timers of the objects inserted with a lifetime. per_object is the old (and the default) mode:
    // every object owns a steady_timer, which is simple and precise. per_container keeps one timer and one queue of
    // deadlines for the whole container, so tens of thousands of waiting objects cost one timer instead of many.
    enum class timer_mode {
        per_object,
        per_container
    };

    namespace detail {
        template <typename T>
        inline constexpr bool always_false = false;

        // One counter for the containers of all types: the objects tell the containers apart by this id
        inline uint64_t next_container_id() {
            static std::atomic<uint64_t> counter {1};
            return counter.fetch_add(1, std::memory_order_relaxed);
        }

        inline void default_timed_exception_handler(const std::exception_ptr error) {
            try {
                if (error) std::rethrow_exception(error);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "ashprenger::timed: exception in a hook: %s\n", e.what());
            } catch (...) {
                std::fprintf(stderr, "ashprenger::timed: unknown exception in a hook\n");
            }
        }

        // T5: the handler of the exceptions that leave on_timeout/on_erase/on_clear/on_detach
        inline std::mutex& timed_exception_mutex() {
            static std::mutex mutex;
            return mutex;
        }

        inline std::function<void(std::exception_ptr)>& timed_exception_handler() {
            static std::function<void(std::exception_ptr)> handler = default_timed_exception_handler;
            return handler;
        }

        // The callback overload of map emplace() (T1) is told whether the key was new
        template <typename T, typename... Args>
        inline constexpr bool first_is_emplace_callback = false;

        template <typename T, typename First, typename... Rest>
        inline constexpr bool first_is_emplace_callback<T, First, Rest...> =
            std::invocable<std::decay_t<First>&, std::weak_ptr<T>, bool>;
    }

    template <typename C>
    concept sequence_container = requires(C c, typename C::value_type v) { c.push_back(v); };

    template <typename C>
    concept rnd_access_container = sequence_container<C> && requires(C c, std::size_t i) { c[i]; c.size(); };

    template <typename C>
    concept map_container = requires { typename C::key_type; typename C::mapped_type; };

    template <typename C>
    concept set_container = requires { typename C::key_type; } && !map_container<C>;

    template <typename Container, timer_mode Mode = timer_mode::per_object>
    class timed_container;

    class timed_object : public std::enable_shared_from_this<timed_object> {
    public:
        explicit timed_object(asio::io_context& ioc);
        explicit timed_object(const asio::any_io_executor& executor);
        virtual ~timed_object() = default;

        // The lifetime of the object is the maximum of every lifetime that was given to it (T6): start_timer() and
        // every attach_container() with a lifetime can only extend it. stop_timer() cancels all of them.
        void start_timer(std::chrono::steady_clock::duration lifetime);
        void stop_timer();

        void destroy();

        // T5: where an exception that leaves a hook goes. The default prints it to stderr and does not stop the loop.
        static void set_exception_handler(std::function<void(std::exception_ptr)> handler);
        static std::function<void(std::exception_ptr)> exception_handler();

    protected:
        virtual void on_timeout() {}
        virtual void on_erase() {} // on destroy() / erase / erase_at
        virtual void on_clear() {} // the container was cleared with clear()
        virtual void on_detach(uint64_t /*container_id*/) {} // the object was detached from one container and lives on

    private:
        template <typename C, timer_mode M>
        friend class timed_container;

        using clock = std::chrono::steady_clock;

        struct container_binding {
            uint64_t container_id;
            std::function<void()> erase_fn;
            std::optional<clock::time_point> deadline;
        };

        template <typename Func>
        static void call_guarded(const char* name, Func&& fn);

        std::optional<clock::time_point> effective_deadline_locked() const;
        std::optional<clock::time_point> effective_deadline() const;
        void arm_timer();
        void attach_container(uint64_t container_id, std::function<void()> erase_fn,
                              std::optional<std::chrono::steady_clock::duration> lifetime, bool manage_timer);
        void detach_container(uint64_t container_id, bool cleared = false);
        void erase_from_all_containers();
        void expire_now();
        void request_expire();
        [[nodiscard]] bool is_destroyed() const;
        [[nodiscard]] std::optional<clock::time_point> deadline() const { return effective_deadline(); }

        asio::any_io_executor executor_;
        std::optional<asio::steady_timer> timer_;
        // The fields below are read from the strand of a per_container container and written on the executor of the
        // object, so they are guarded by this mutex. The timer itself belongs to the executor and needs no lock.
        mutable std::mutex state_mutex_;
        std::optional<clock::time_point> own_deadline_;
        std::vector<container_binding> bindings_;
        bool object_timer_enabled_ = false;
        bool is_destroyed_ = false;
    };

    template <typename T>
    concept timed_object_ptr = requires(T ptr) {
        typename T::element_type;
        requires std::derived_from<typename T::element_type, timed_object>;
        requires std::same_as<std::decay_t<T>, std::shared_ptr<typename T::element_type>>;
    };

    inline timed_object::timed_object(asio::io_context& ioc) : executor_(asio::make_strand(ioc.get_executor())) {}
    inline timed_object::timed_object(const asio::any_io_executor& executor) : executor_(asio::make_strand(executor)) {}

    template <typename Func>
    inline void timed_object::call_guarded(const char* name, Func&& fn) {
        try {
            std::forward<Func>(fn)();
        } catch (...) {
            (void) name;
            auto handler = exception_handler();
            try {
                if (handler) handler(std::current_exception());
                else detail::default_timed_exception_handler(std::current_exception());
            } catch (...) {
                // a handler that throws must not break the loop either
            }
        }
    }

    inline void timed_object::set_exception_handler(std::function<void(std::exception_ptr)> handler) {
        std::lock_guard lock(detail::timed_exception_mutex());
        detail::timed_exception_handler() = std::move(handler);
    }

    inline std::function<void(std::exception_ptr)> timed_object::exception_handler() {
        std::lock_guard lock(detail::timed_exception_mutex());
        return detail::timed_exception_handler();
    }

    inline bool timed_object::is_destroyed() const {
        std::lock_guard lock(state_mutex_);
        return is_destroyed_;
    }

    inline std::optional<timed_object::clock::time_point> timed_object::effective_deadline_locked() const {
        auto result = own_deadline_;
        for (const auto& binding : bindings_) {
            if (binding.deadline && (!result || *binding.deadline > *result)) result = binding.deadline;
        }
        return result;
    }

    inline std::optional<timed_object::clock::time_point> timed_object::effective_deadline() const {
        std::lock_guard lock(state_mutex_);
        return effective_deadline_locked();
    }

    inline void timed_object::arm_timer() {
        bool enabled = false;
        std::optional<clock::time_point> deadline_value;
        {
            std::lock_guard lock(state_mutex_);
            enabled = object_timer_enabled_;
            deadline_value = effective_deadline_locked();
        }
        if (!enabled && !timer_) return;
        if (!deadline_value) {
            if (timer_) timer_->cancel();
            return;
        }
        if (!timer_) timer_.emplace(executor_);
        timer_->expires_at(*deadline_value);
        timer_->async_wait([weak = weak_from_this()](const boost::system::error_code& ec) {
            if (ec) return;
            const auto self = weak.lock();
            if (!self) return;
            bool destroyed = false;
            std::optional<clock::time_point> effective;
            {
                std::lock_guard lock(self->state_mutex_);
                destroyed = self->is_destroyed_;
                effective = self->effective_deadline_locked();
            }
            if (destroyed || !effective) return;
            if (clock::now() < *effective) {
                self->arm_timer();
                return;
            }
            self->expire_now();
        });
    }

    inline void timed_object::start_timer(std::chrono::steady_clock::duration lifetime) {
        asio::dispatch(executor_, [self = shared_from_this(), lifetime]() {
            {
                std::lock_guard lock(self->state_mutex_);
                if (self->is_destroyed_) return;
                const auto candidate = clock::now() + lifetime;
                if (!self->own_deadline_ || candidate > *self->own_deadline_) self->own_deadline_ = candidate;
                self->object_timer_enabled_ = true;
            }
            self->arm_timer();
        });
    }

    inline void timed_object::stop_timer() {
        asio::dispatch(executor_, [self = shared_from_this()]() {
            {
                std::lock_guard lock(self->state_mutex_);
                if (self->is_destroyed_) return;
                self->own_deadline_.reset();
                for (auto& binding : self->bindings_) binding.deadline.reset();
            }
            self->arm_timer();
        });
    }

    inline void timed_object::destroy() {
        asio::dispatch(executor_, [self = shared_from_this()]() {
            {
                std::lock_guard lock(self->state_mutex_);
                if (self->is_destroyed_) return;
                self->is_destroyed_ = true;
                self->own_deadline_.reset();
            }
            if (self->timer_) self->timer_->cancel();
            call_guarded("on_erase", [&self]() { self->on_erase(); });
            self->erase_from_all_containers();
        });
    }

    inline void timed_object::expire_now() {
        {
            std::lock_guard lock(state_mutex_);
            if (is_destroyed_) return;
            is_destroyed_ = true;
            own_deadline_.reset();
        }
        if (timer_) timer_->cancel();
        call_guarded("on_timeout", [this]() { on_timeout(); });
        erase_from_all_containers();
    }

    inline void timed_object::request_expire() {
        asio::dispatch(executor_, [self = shared_from_this()]() {
            bool destroyed = false;
            std::optional<clock::time_point> effective;
            {
                std::lock_guard lock(self->state_mutex_);
                destroyed = self->is_destroyed_;
                effective = self->effective_deadline_locked();
            }
            if (destroyed || !effective || clock::now() < *effective) return;
            self->expire_now();
        });
    }

    inline void timed_object::attach_container(const uint64_t container_id, std::function<void()> erase_fn,
                                               const std::optional<std::chrono::steady_clock::duration> lifetime,
                                               const bool manage_timer) {
        const auto self = shared_from_this();
        bool destroyed = false;
        {
            std::lock_guard lock(state_mutex_);
            if (is_destroyed_) {
                destroyed = true;
            } else {
                container_binding binding {container_id, std::move(erase_fn), std::nullopt};
                if (lifetime) binding.deadline = clock::now() + *lifetime;
                bindings_.push_back(std::move(binding));
                if (manage_timer) object_timer_enabled_ = true;
            }
        }
        if (destroyed) {
            asio::dispatch(executor_, [self, erase_fn = std::move(erase_fn)]() mutable {
                call_guarded("erase_fn", [&erase_fn]() { erase_fn(); });
            });
            return;
        }
        if (manage_timer) asio::dispatch(executor_, [self]() { self->arm_timer(); });
    }

    inline void timed_object::detach_container(const uint64_t container_id, const bool cleared) {
        // The binding is removed now under the lock: a clear() followed by a new insertion of the same object must not
        // have the old detach remove the new binding. Only the hooks and the timer run on the executor of the object.
        bool changed = false;
        {
            std::lock_guard lock(state_mutex_);
            if (is_destroyed_) return;
            const auto old_size = bindings_.size();
            std::erase_if(bindings_, [container_id](const container_binding& b) {
                return b.container_id == container_id;
            });
            changed = bindings_.size() != old_size;
        }
        if (!changed) return;
        const auto self = shared_from_this();
        asio::dispatch(executor_, [self, container_id, cleared]() {
            {
                std::lock_guard lock(self->state_mutex_);
                if (self->is_destroyed_) return;
            }
            if (cleared) call_guarded("on_clear", [&self]() { self->on_clear(); });
            call_guarded("on_detach", [&self, container_id]() { self->on_detach(container_id); });
            self->arm_timer();
        });
    }

    inline void timed_object::erase_from_all_containers() {
        std::vector<container_binding> current;
        {
            std::lock_guard lock(state_mutex_);
            current = std::move(bindings_);
            bindings_.clear();
        }
        for (auto& binding : current) {
            if (binding.erase_fn) {
                call_guarded("erase_fn", [&binding]() { binding.erase_fn(); });
            }
        }
    }

    // -----------------------------------------------------------------------------------------------
    // timed_container
    // -----------------------------------------------------------------------------------------------
    template <typename Container, timer_mode Mode>
    class timed_container {
    public:
        // T9: there are no begin()/end() and no Iterator typedefs: the elements live on the strand of the
        // container, so an iterator handed out here would be a race. Use async_with_lock(), for_each() or find().
        explicit timed_container(asio::io_context& ioc);
        explicit timed_container(const asio::any_io_executor& executor);

        // -- vector, list, deque
        template <std::derived_from<timed_object> T, typename... Args>
        requires sequence_container<Container>
        std::weak_ptr<T> emplace_back(std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args);

        // -- map, unordered_map (T1: the callback is told whether the key was new)
        template <std::derived_from<timed_object> T, typename Key, typename... Args>
        requires map_container<Container> && (!detail::first_is_emplace_callback<T, Args...>)
        std::weak_ptr<T> emplace(Key key, std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args);

        template <std::derived_from<timed_object> T, typename Key, typename Callback, typename... Args>
        requires map_container<Container> && std::invocable<Callback&, std::weak_ptr<T>, bool>
        std::weak_ptr<T> emplace(Key key, std::optional<std::chrono::steady_clock::duration> lifetime, Callback&& on_result, Args&&... args);

        // T1: destroys the object under the key first, then inserts the new one
        template <std::derived_from<timed_object> T, typename Key, typename... Args>
        requires map_container<Container>
        std::weak_ptr<T> insert_or_assign(Key key, std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args);

        // -- set, unordered_set
        template <std::derived_from<timed_object> T, typename... Args>
        requires set_container<Container>
        std::weak_ptr<T> emplace(std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args);

        // -- vector, list, deque
        template <std::derived_from<timed_object> T>
        requires sequence_container<Container>
        void push_back(std::shared_ptr<T> obj, std::optional<std::chrono::steady_clock::duration> lifetime = std::nullopt);

        template <std::derived_from<timed_object> T>
        requires sequence_container<Container>
        void emplace_back(std::shared_ptr<T> obj, std::optional<std::chrono::steady_clock::duration> lifetime = std::nullopt);

        template <std::derived_from<timed_object> T, typename... Args>
        requires sequence_container<Container> &&
                 (sizeof...(Args) == 0 || (!std::convertible_to<std::tuple_element_t<0, std::tuple<Args...>>,
                 std::optional<std::chrono::steady_clock::duration>> && !timed_object_ptr<std::tuple_element_t<0, std::tuple<Args...>>>))
        std::weak_ptr<T> emplace_back(Args&&... args);

        // -- map, unordered_map
        template <std::derived_from<timed_object> T, typename Key>
        requires map_container<Container>
        void emplace(Key key, std::shared_ptr<T> obj, std::optional<std::chrono::steady_clock::duration> lifetime = std::nullopt);

        // -- set, unordered_set
        template <std::derived_from<timed_object> T>
        requires set_container<Container>
        void emplace(std::shared_ptr<T> obj, std::optional<std::chrono::steady_clock::duration> lifetime = std::nullopt);

        // -- map, unordered_map
        template <typename Key>
        requires map_container<Container>
        void erase(Key key);

        // -- set, unordered_set
        template <std::derived_from<timed_object> T>
        requires set_container<Container>
        void erase(std::shared_ptr<T> obj);

        // -- vector, list, deque
        template <std::derived_from<timed_object> T>
        requires sequence_container<Container>
        void erase(std::shared_ptr<T> obj);

        // -- vector, deque
        template <std::derived_from<timed_object> T>
        requires rnd_access_container<Container>
        void erase_at(std::size_t index);

        void clear();

        // T3: the safe ways to read the container. The callback is called on the strand of the container.
        template <typename Func>
        void async_with_lock(Func&& func); // func(const Container&)

        // The old name, kept for the transition (mail still calls it); it gives a mutable reference.
        template <typename Func>
        void with_lock(Func&& func); // func(Container&)

        template <typename Callback>
        void size(Callback&& cb); // cb(std::size_t)

        template <typename Key, typename Callback>
        requires (map_container<Container> || set_container<Container>)
        void contains(const Key& key, Callback&& cb); // cb(bool)

        template <typename Key, typename Callback>
        requires (map_container<Container> || set_container<Container>)
        void find(const Key& key, Callback&& cb); // cb(shared_ptr) - empty if there is no such key

        // T9: reads every element on the strand: func(key, mapped) for a map, func(element) otherwise
        template <typename Func>
        void for_each(Func&& func);

    private:
        using clock = std::chrono::steady_clock;

        struct queue_entry {
            std::weak_ptr<timed_object> object;
            const timed_object* raw {nullptr};
        };

        // The state is shared with the handlers that are queued on the strand, so the handlers stay valid
        // when the container is destroyed before they run. The objects hold it only weakly.
        struct state {
            state(const asio::any_io_executor& executor, const uint64_t id)
                : strand_(asio::make_strand(executor)), container_id_(id) {}
            using queue_t = std::multimap<clock::time_point, queue_entry>;
            asio::strand<asio::any_io_executor> strand_;
            uint64_t container_id_;
            Container container_;
            // T7: the deadlines of the objects of this container (per_container mode), and the reverse index
            // object -> its queue entries, so that removing one object does not scan the whole queue
            queue_t timer_queue_;
            std::unordered_map<const timed_object*, std::vector<typename queue_t::iterator>> queue_index_;
            std::optional<asio::steady_timer> timer_;
        };

        asio::io_context* ioc_ = nullptr;
        std::shared_ptr<state> st_;

        template <std::derived_from<timed_object> T, typename... Args>
        std::shared_ptr<T> create_object(Args&&... args);

        // Schedules the lifetime of an inserted object: the object's timer (per_object) or the queue of the
        // container (per_container). Runs on the strand of the container; static so a queued handler does not keep a
        // pointer to a container that may be destroyed before the handler runs.
        static void schedule_lifetime(const std::shared_ptr<state>& s, const std::shared_ptr<timed_object>& obj,
                               std::optional<std::chrono::steady_clock::duration> lifetime,
                               std::function<void()> erase_fn);

        static void arm_state_timer(const std::shared_ptr<state>& s);
        static void process_timer_queue(const std::shared_ptr<state>& s);
        static void push_to_queue(state& s, const std::shared_ptr<timed_object>& obj, clock::time_point deadline);
        static void erase_from_queue(state& s, const timed_object* object);
        static void remove_from_queue(const std::shared_ptr<state>& s, const timed_object* object);
    };

    template <typename Container, timer_mode Mode>
    timed_container<Container, Mode>::timed_container(asio::io_context& ioc)
        : ioc_(&ioc), st_(std::make_shared<state>(ioc.get_executor(), detail::next_container_id())) {}

    template <typename Container, timer_mode Mode>
    timed_container<Container, Mode>::timed_container(const asio::any_io_executor& executor)
        : st_(std::make_shared<state>(executor, detail::next_container_id())) {}

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::push_to_queue(state& s, const std::shared_ptr<timed_object>& obj,
        const clock::time_point deadline) {
        if constexpr (Mode == timer_mode::per_container) {
            const auto inserted = s.timer_queue_.emplace(deadline, queue_entry {std::weak_ptr<timed_object>(obj), obj.get()});
            s.queue_index_[obj.get()].push_back(inserted);
        }
    }

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::schedule_lifetime(const std::shared_ptr<state>& s,
        const std::shared_ptr<timed_object>& obj,
        const std::optional<std::chrono::steady_clock::duration> lifetime,
        std::function<void()> erase_fn) {
        if constexpr (Mode == timer_mode::per_container) {
            obj->attach_container(s->container_id_, std::move(erase_fn), lifetime, false);
            if (lifetime) {
                push_to_queue(*s, obj, clock::now() + *lifetime);
                arm_state_timer(s);
            }
        } else {
            obj->attach_container(s->container_id_, std::move(erase_fn), lifetime, true);
        }
    }

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::arm_state_timer(const std::shared_ptr<state>& s) {
        if constexpr (Mode == timer_mode::per_container) {
            if (s->timer_queue_.empty()) {
                if (s->timer_) s->timer_->cancel();
                return;
            }
            if (!s->timer_) s->timer_.emplace(s->strand_);
            s->timer_->expires_at(s->timer_queue_.begin()->first);
            s->timer_->async_wait([weak = std::weak_ptr<state>(s)](const boost::system::error_code& ec) {
                if (ec) return;
                const auto st = weak.lock();
                if (!st) return;
                process_timer_queue(st);
            });
        }
    }

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::process_timer_queue(const std::shared_ptr<state>& s) {
        if constexpr (Mode == timer_mode::per_container) {
            const auto now = clock::now();
            while (!s->timer_queue_.empty() && s->timer_queue_.begin()->first <= now) {
                const auto it = s->timer_queue_.begin();
                const auto entry = it->second;
                if (const auto indexed = s->queue_index_.find(entry.raw); indexed != s->queue_index_.end()) {
                    std::erase(indexed->second, it);
                    if (indexed->second.empty()) s->queue_index_.erase(indexed);
                }
                s->timer_queue_.erase(it);
                const auto obj = entry.object.lock();
                if (!obj || obj->is_destroyed()) continue;
                const auto effective = obj->deadline();
                if (!effective) continue; // stop_timer() was called: the object stays in its containers
                if (*effective > now) {
                    push_to_queue(*s, obj, *effective);
                    continue;
                }
                obj->request_expire();
            }
            arm_state_timer(s);
        }
    }

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::erase_from_queue(state& s, const timed_object* object) {
        if constexpr (Mode == timer_mode::per_container) {
            const auto indexed = s.queue_index_.find(object);
            if (indexed == s.queue_index_.end()) return;
            for (const auto it : indexed->second) s.timer_queue_.erase(it);
            s.queue_index_.erase(indexed);
        }
    }

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::remove_from_queue(const std::shared_ptr<state>& s, const timed_object* object) {
        if constexpr (Mode == timer_mode::per_container) {
            erase_from_queue(*s, object);
            arm_state_timer(s);
        }
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename... Args>
    std::shared_ptr<T> timed_container<Container, Mode>::create_object(Args&&... args) {
        // T4: the object always gets the executor (the strand) of the container
        if constexpr (std::constructible_from<T, asio::any_io_executor, Args...>) {
            return std::make_shared<T>(asio::any_io_executor(st_->strand_), std::forward<Args>(args)...);
        } else if constexpr (std::constructible_from<T, asio::strand<asio::any_io_executor>, Args...>) {
            return std::make_shared<T>(st_->strand_, std::forward<Args>(args)...);
        } else if constexpr (std::constructible_from<T, asio::io_context&, Args...>) {
            // Compatibility with the old constructors taking io_context&; a container made from an executor has no
            // io_context to give
            if (ioc_) return std::make_shared<T>(*ioc_, std::forward<Args>(args)...);
            throw std::invalid_argument("timed_container: the container was made from an executor, but the object needs io_context&");
        } else {
            static_assert(detail::always_false<T>,
                "T cannot be constructed from the executor of its container");
        }
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename... Args>
    requires sequence_container<Container>
    std::weak_ptr<T> timed_container<Container, Mode>::emplace_back(
            const std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args) {
        auto obj = create_object<T>(std::forward<Args>(args)...);
        push_back(obj, lifetime);
        return obj;
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename Key, typename... Args>
    requires map_container<Container> && (!detail::first_is_emplace_callback<T, Args...>)
    std::weak_ptr<T> timed_container<Container, Mode>::emplace(const Key key,
            const std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args) {
        auto obj = create_object<T>(std::forward<Args>(args)...);
        asio::post(st_->strand_, [s = st_, key, obj, lifetime]() mutable {
            auto [it, inserted] = s->container_.emplace(std::move(key), obj);
            if (!inserted) return;
            const auto* raw = obj.get();
            std::function<void()> erase_fn = [w = std::weak_ptr<state>(s), name = it->first, raw]() {
                if (const auto st = w.lock()) {
                    asio::post(st->strand_, [st, name, raw]() {
                        if (const auto found = st->container_.find(name);
                            found != st->container_.end() && found->second.get() == raw)
                            st->container_.erase(found);
                        timed_container::remove_from_queue(st, raw);
                    });
                }
            };
            schedule_lifetime(s, obj, lifetime, std::move(erase_fn));
        });
        return obj;
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename Key, typename Callback, typename... Args>
    requires map_container<Container> && std::invocable<Callback&, std::weak_ptr<T>, bool>
    std::weak_ptr<T> timed_container<Container, Mode>::emplace(const Key key,
            const std::optional<std::chrono::steady_clock::duration> lifetime, Callback&& on_result, Args&&... args) {
        auto obj = create_object<T>(std::forward<Args>(args)...);
        asio::post(st_->strand_, [s = st_, key, obj, lifetime, cb = std::forward<Callback>(on_result)]() mutable {
            auto [it, inserted] = s->container_.emplace(std::move(key), obj);
            if (inserted) {
                const auto* raw = obj.get();
                std::function<void()> erase_fn = [w = std::weak_ptr<state>(s), name = it->first, raw]() {
                    if (const auto st = w.lock()) {
                        asio::post(st->strand_, [st, name, raw]() {
                            if (const auto found = st->container_.find(name);
                                found != st->container_.end() && found->second.get() == raw)
                                st->container_.erase(found);
                            timed_container::remove_from_queue(st, raw);
                        });
                    }
                };
                schedule_lifetime(s, obj, lifetime, std::move(erase_fn));
            }
            timed_object::call_guarded("emplace callback", [&]() { cb(std::weak_ptr<T>(obj), inserted); });
        });
        return obj;
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename Key, typename... Args>
    requires map_container<Container>
    std::weak_ptr<T> timed_container<Container, Mode>::insert_or_assign(const Key key,
            const std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args) {
        auto obj = create_object<T>(std::forward<Args>(args)...);
        asio::post(st_->strand_, [s = st_, key, obj, lifetime]() mutable {
            auto [it, inserted] = s->container_.try_emplace(std::move(key), obj);
            std::shared_ptr<timed_object> old;
            if (!inserted) {
                old = it->second;
                it->second = obj;
            }
            const auto* raw = obj.get();
            std::function<void()> erase_fn = [w = std::weak_ptr<state>(s), name = it->first, raw]() {
                if (const auto st = w.lock()) {
                    asio::post(st->strand_, [st, name, raw]() {
                        if (const auto found = st->container_.find(name);
                            found != st->container_.end() && found->second.get() == raw)
                            st->container_.erase(found);
                        timed_container::remove_from_queue(st, raw);
                    });
                }
            };
            schedule_lifetime(s, obj, lifetime, std::move(erase_fn));
            // The old object is destroyed after the new one is in place: its erase_fn compares the pointer and does
            // not touch the new member (T1)
            if (old) {
                remove_from_queue(s, old.get());
                old->destroy();
            }
        });
        return obj;
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename... Args>
    requires set_container<Container>
    std::weak_ptr<T> timed_container<Container, Mode>::emplace(
            const std::optional<std::chrono::steady_clock::duration> lifetime, Args&&... args) {
        auto obj = create_object<T>(std::forward<Args>(args)...);
        emplace(obj, lifetime);
        return obj;
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T>
    requires sequence_container<Container>
    void timed_container<Container, Mode>::push_back(std::shared_ptr<T> obj,
            const std::optional<std::chrono::steady_clock::duration> lifetime) {
        if (!obj) return;
        asio::post(st_->strand_, [s = st_, obj = std::move(obj), lifetime]() {
            s->container_.push_back(obj);
            using object_t = std::remove_cvref_t<typename Container::value_type::element_type>;
            std::weak_ptr<object_t> weak_obj = obj;
            std::function<void()> erase_fn = [w = std::weak_ptr<state>(s), weak_obj]() {
                if (const auto st = w.lock()) {
                    asio::post(st->strand_, [st, weak_obj]() {
                        const auto ptr = weak_obj.lock();
                        if (ptr) {
                            auto& c = st->container_;
                            c.erase(std::remove(c.begin(), c.end(), ptr), c.end());
                        }
                        timed_container::remove_from_queue(st, ptr.get());
                    });
                }
            };
            schedule_lifetime(s, obj, lifetime, std::move(erase_fn));
        });
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T>
    requires sequence_container<Container>
    void timed_container<Container, Mode>::emplace_back(std::shared_ptr<T> obj,
            const std::optional<std::chrono::steady_clock::duration> lifetime) {
        push_back(std::move(obj), lifetime);
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename... Args>
    requires sequence_container<Container> &&
             (sizeof...(Args) == 0 || (!std::convertible_to<std::tuple_element_t<0, std::tuple<Args...>>,
             std::optional<std::chrono::steady_clock::duration>> && !timed_object_ptr<std::tuple_element_t<0, std::tuple<Args...>>>))
    std::weak_ptr<T> timed_container<Container, Mode>::emplace_back(Args&&... args) {
        auto obj = create_object<T>(std::forward<Args>(args)...);
        push_back(obj, std::nullopt);
        return obj;
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T, typename Key>
    requires map_container<Container>
    void timed_container<Container, Mode>::emplace(const Key key, std::shared_ptr<T> obj,
            const std::optional<std::chrono::steady_clock::duration> lifetime) {
        if (!obj) return;
        asio::post(st_->strand_, [s = st_, key, obj = std::move(obj), lifetime]() mutable {
            auto [it, inserted] = s->container_.emplace(std::move(key), obj);
            if (!inserted) return;
            const auto* raw = obj.get();
            std::function<void()> erase_fn = [w = std::weak_ptr<state>(s), name = it->first, raw]() {
                if (const auto st = w.lock()) {
                    asio::post(st->strand_, [st, name, raw]() {
                        if (const auto found = st->container_.find(name);
                            found != st->container_.end() && found->second.get() == raw)
                            st->container_.erase(found);
                        timed_container::remove_from_queue(st, raw);
                    });
                }
            };
            schedule_lifetime(s, obj, lifetime, std::move(erase_fn));
        });
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T>
    requires set_container<Container>
    void timed_container<Container, Mode>::emplace(std::shared_ptr<T> obj,
            const std::optional<std::chrono::steady_clock::duration> lifetime) {
        if (!obj) return;
        asio::post(st_->strand_, [s = st_, obj = std::move(obj), lifetime]() {
            typename Container::value_type elem = obj;
            auto [it, inserted] = s->container_.emplace(elem);
            (void) it;
            if (!inserted) return;
            using object_t = std::remove_cvref_t<typename Container::value_type::element_type>;
            std::weak_ptr<object_t> weak_obj = obj;
            std::function<void()> erase_fn = [w = std::weak_ptr<state>(s), weak_obj]() {
                if (const auto st = w.lock()) {
                    asio::post(st->strand_, [st, weak_obj]() {
                        const auto ptr = weak_obj.lock();
                        if (ptr) st->container_.erase(ptr);
                        timed_container::remove_from_queue(st, ptr.get());
                    });
                }
            };
            schedule_lifetime(s, obj, lifetime, std::move(erase_fn));
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Key>
    requires map_container<Container>
    void timed_container<Container, Mode>::erase(Key key) {
        asio::post(st_->strand_, [s = st_, key = std::move(key)]() {
            if (const auto it = s->container_.find(key); it != s->container_.end()) {
                const auto obj = it->second;
                s->container_.erase(it);
                if (obj) {
                    remove_from_queue(s, obj.get());
                    obj->destroy();
                }
            }
        });
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T>
    requires set_container<Container>
    void timed_container<Container, Mode>::erase(std::shared_ptr<T> obj) {
        if (!obj) return;
        asio::post(st_->strand_, [s = st_, obj = std::move(obj)]() {
            typename Container::value_type elem = obj;
            if (const auto it = s->container_.find(elem); it != s->container_.end()) {
                const auto stored = *it;
                s->container_.erase(it);
                if (stored) {
                    remove_from_queue(s, stored.get());
                    stored->destroy();
                }
            }
        });
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T>
    requires sequence_container<Container>
    void timed_container<Container, Mode>::erase(std::shared_ptr<T> obj) {
        if (!obj) return;
        asio::post(st_->strand_, [s = st_, obj = std::move(obj)]() {
            typename Container::value_type elem = obj;
            if (const auto it = std::find(s->container_.begin(), s->container_.end(), elem); it != s->container_.end()) {
                const auto stored = *it;
                s->container_.erase(it);
                if (stored) {
                    remove_from_queue(s, stored.get());
                    stored->destroy();
                }
            }
        });
    }

    template <typename Container, timer_mode Mode>
    template <std::derived_from<timed_object> T>
    requires rnd_access_container<Container>
    void timed_container<Container, Mode>::erase_at(const std::size_t index) {
        asio::post(st_->strand_, [s = st_, index]() {
            if (index < s->container_.size()) {
                const auto obj = s->container_[index];
                s->container_.erase(s->container_.begin() + static_cast<std::ptrdiff_t>(index));
                if (obj) {
                    remove_from_queue(s, obj.get());
                    obj->destroy();
                }
            }
        });
    }

    template <typename Container, timer_mode Mode>
    void timed_container<Container, Mode>::clear() {
        asio::post(st_->strand_, [s = st_]() {
            Container temp = std::move(s->container_);
            s->container_.clear();
            if constexpr (Mode == timer_mode::per_container) {
                // No entry of the queue may expire an object that is no longer in this container
                s->timer_queue_.clear();
                s->queue_index_.clear();
                arm_state_timer(s);
            }
            if constexpr (map_container<Container>) {
                for (auto& [key, obj] : temp) { (void) key; if (obj) obj->detach_container(s->container_id_, true); }
            } else {
                for (auto& obj : temp) { if (obj) obj->detach_container(s->container_id_, true); }
            }
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Func>
    void timed_container<Container, Mode>::async_with_lock(Func&& func) {
        asio::post(st_->strand_, [s = st_, func = std::forward<Func>(func)]() mutable {
            timed_object::call_guarded("async_with_lock", [&]() { func(std::as_const(s->container_)); });
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Func>
    void timed_container<Container, Mode>::with_lock(Func&& func) {
        asio::post(st_->strand_, [s = st_, func = std::forward<Func>(func)]() mutable {
            timed_object::call_guarded("with_lock", [&]() { func(s->container_); });
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Callback>
    void timed_container<Container, Mode>::size(Callback&& cb) {
        asio::post(st_->strand_, [s = st_, cb = std::forward<Callback>(cb)]() mutable {
            timed_object::call_guarded("size", [&]() { cb(s->container_.size()); });
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Key, typename Callback>
    requires (map_container<Container> || set_container<Container>)
    void timed_container<Container, Mode>::contains(const Key& key, Callback&& cb) {
        asio::post(st_->strand_, [s = st_, key, cb = std::forward<Callback>(cb)]() mutable {
            timed_object::call_guarded("contains", [&]() { cb(s->container_.contains(key)); });
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Key, typename Callback>
    requires (map_container<Container> || set_container<Container>)
    void timed_container<Container, Mode>::find(const Key& key, Callback&& cb) {
        asio::post(st_->strand_, [s = st_, key, cb = std::forward<Callback>(cb)]() mutable {
            timed_object::call_guarded("find", [&]() {
                const auto it = s->container_.find(key);
                if constexpr (map_container<Container>) {
                    using mapped = typename Container::mapped_type;
                    cb(it == s->container_.end() ? mapped {} : it->second);
                } else {
                    using value = typename Container::value_type;
                    cb(it == s->container_.end() ? value {} : *it);
                }
            });
        });
    }

    template <typename Container, timer_mode Mode>
    template <typename Func>
    void timed_container<Container, Mode>::for_each(Func&& func) {
        asio::post(st_->strand_, [s = st_, func = std::forward<Func>(func)]() mutable {
            timed_object::call_guarded("for_each", [&]() {
                if constexpr (map_container<Container>) {
                    for (const auto& [key, obj] : s->container_) func(key, obj);
                } else {
                    for (const auto& obj : s->container_) func(obj);
                }
            });
        });
    }
}

#endif //ASHPRENGER_TIMED_HPP