// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The tests of timed objects and containers (to-do T1-T9). Without network, without a test framework: every test
// has its own io_context, the durations have a wide margin.

#include <ashprenger/containers.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <iostream>
#include <list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
    using namespace ashprenger;
    namespace asio = boost::asio;
    using namespace std::chrono_literals;

    int failures = 0;

    void check(const bool condition, const std::string& name) {
        if (!condition) {
            ++failures;
            std::cout << "FAIL  " << name << std::endl;
        }
    }

    struct stats {
        std::atomic<int> timeout {0};
        std::atomic<int> erase {0};
        std::atomic<int> clear {0};
        std::atomic<int> detach {0};
        std::atomic<std::uint64_t> last_detach {0};
    };

    struct item : timed_object {
        item(const asio::any_io_executor& executor, std::shared_ptr<stats> counters, const int id)
            : timed_object(executor), counters_(std::move(counters)), id_(id) {}
        [[nodiscard]] int id() const noexcept { return id_; }

    protected:
        void on_timeout() override { ++counters_->timeout; }
        void on_erase() override { ++counters_->erase; }
        void on_clear() override { ++counters_->clear; }
        void on_detach(const uint64_t container_id) override {
            ++counters_->detach;
            counters_->last_detach = container_id;
        }

    private:
        std::shared_ptr<stats> counters_;
        int id_;
    };

    // The old style constructor (io_context&): the container made from an io_context keeps it for compatibility (T4)
    struct legacy_item : timed_object {
        legacy_item(asio::io_context& ioc, std::shared_ptr<stats> counters, const int id)
            : timed_object(ioc), counters_(std::move(counters)), id_(id) {}
        [[nodiscard]] int id() const noexcept { return id_; }

    protected:
        void on_timeout() override { ++counters_->timeout; }

    private:
        std::shared_ptr<stats> counters_;
        int id_;
    };

    // A hook that throws must not stop the loop; its exception goes to the handler (T5)
    struct throwing_item : timed_object {
        throwing_item(const asio::any_io_executor& executor, std::shared_ptr<stats> counters)
            : timed_object(executor), counters_(std::move(counters)) {}

    protected:
        void on_timeout() override {
            ++counters_->timeout;
            throw std::runtime_error("timeout hook");
        }
        void on_erase() override {
            ++counters_->erase;
            throw std::runtime_error("erase hook");
        }

    private:
        std::shared_ptr<stats> counters_;
    };

    struct test_loop {
        asio::io_context ioc;
        asio::executor_work_guard<asio::io_context::executor_type> work {asio::make_work_guard(ioc)};

        void run_for(const std::chrono::milliseconds duration) {
            ioc.run_for(duration);
            ioc.restart();
        }
    };

    using map_t = std::unordered_map<int, std::shared_ptr<item>>;

    // T1: duplicate key, callback, erase_fn by the expected object, insert_or_assign
    void test_map_duplicates() {
        test_loop loop;
        timed_container<map_t> container(loop.ioc);
        const auto counters = std::make_shared<stats>();

        bool called = false;
        bool inserted = false;
        std::weak_ptr<item> first;
        container.emplace<item>(1, std::nullopt,
            [&](const std::weak_ptr<item> object, const bool was_inserted) {
                called = true;
                inserted = was_inserted;
                first = object;
            }, counters, 10);
        loop.run_for(10ms);
        check(called && inserted && !first.expired(), "T1: emplace callback says inserted");

        // A duplicate: the returned weak_ptr expires and the callback is told
        const auto duplicate = container.emplace<item>(1, std::nullopt, counters, 11);
        bool called_duplicate = false;
        bool inserted_duplicate = true;
        container.emplace<item>(1, std::nullopt,
            [&](const std::weak_ptr<item>, const bool was_inserted) {
                called_duplicate = true;
                inserted_duplicate = was_inserted;
            }, counters, 12);
        loop.run_for(10ms);
        check(duplicate.expired(), "T1: the duplicate weak_ptr is expired");
        check(called_duplicate && !inserted_duplicate, "T1: the duplicate callback says not inserted");

        std::shared_ptr<item> kept;
        container.find(1, [&](std::shared_ptr<item> ptr) { kept = std::move(ptr); });
        bool exists = false;
        container.contains(1, [&](const bool found) { exists = found; });
        container.size([&](const std::size_t size) { check(size == 1, "T1: one member under the key"); });
        loop.run_for(10ms);
        check(exists && kept && kept->id() == 10, "T1: the duplicate does not replace the first object");

        // insert_or_assign destroys the old object and inserts the new one
        const auto old = kept;
        const auto fresh = container.insert_or_assign<item>(1, std::nullopt, counters, 20);
        loop.run_for(10ms);
        kept.reset();
        container.find(1, [&](std::shared_ptr<item> ptr) { kept = std::move(ptr); });
        loop.run_for(10ms);
        check(kept && kept->id() == 20 && fresh.lock() == kept, "T1: insert_or_assign replaces the object");
        check(counters->erase == 1, "T1: insert_or_assign calls on_erase of the old object");

        // erase(key), then a new object under the same key before the erase handler runs
        container.erase(1);
        const auto replacement = container.emplace<item>(1, std::nullopt, counters, 30);
        loop.run_for(10ms);
        kept.reset();
        container.find(1, [&](std::shared_ptr<item> ptr) { kept = std::move(ptr); });
        loop.run_for(10ms);
        check(kept && kept->id() == 30 && !replacement.expired(), "T1: erase(key) does not delete a new object");
        check(counters->erase == 2, "T1: erase(key) calls on_erase");
        (void) old;

        // stop_timer() cancels the lifetime of an object that is already in the container
        const auto stalled = std::make_shared<item>(asio::any_io_executor(loop.ioc.get_executor()), counters, 40);
        container.emplace(2, stalled, 30ms);
        loop.run_for(5ms);
        stalled->stop_timer();
        loop.run_for(60ms);
        container.contains(2, [&](const bool found) { exists = found; });
        loop.run_for(5ms);
        check(exists && counters->timeout == 0, "T1/T6: stop_timer keeps the object in the container");
    }

    // T2: list erases by the weak_ptr, not by an iterator; clear() + timer is safe
    void test_list() {
        test_loop loop;
        timed_container<std::list<std::shared_ptr<item>>> container(loop.ioc);
        const auto counters = std::make_shared<stats>();
        const auto object = std::make_shared<item>(asio::any_io_executor(loop.ioc.get_executor()), counters, 1);
        container.emplace_back(object, 50ms);
        loop.run_for(10ms);
        container.clear();
        loop.run_for(80ms);
        check(counters->clear == 1 && counters->timeout == 0, "T2: clear() + timer does not erase a destroyed list");

        const auto counters2 = std::make_shared<stats>();
        const auto second = std::make_shared<item>(asio::any_io_executor(loop.ioc.get_executor()), counters2, 2);
        container.emplace_back(second, 30ms);
        loop.run_for(60ms);
        check(counters2->timeout == 1, "T2: list timeout calls on_timeout");
        container.size([](const std::size_t size) { check(size == 0, "T2: the timed out object is gone from the list"); });
        loop.run_for(5ms);
    }

    // T3: async_with_lock, size, contains, find; T9: for_each; the old with_lock still works
    void test_reads() {
        test_loop loop;
        timed_container<map_t> container(loop.ioc);
        const auto counters = std::make_shared<stats>();
        container.emplace<item>(5, std::nullopt, counters, 55);
        loop.run_for(5ms);

        container.async_with_lock([](const map_t& map) {
            check(map.size() == 1 && map.at(5)->id() == 55, "T3: async_with_lock gives the container");
        });
        container.contains(5, [](const bool found) { check(found, "T3: contains"); });
        container.contains(6, [](const bool found) { check(!found, "T3: contains of a missing key"); });
        container.find(5, [](std::shared_ptr<item> ptr) {
            check(ptr && ptr->id() == 55, "T3: find gives the object");
        });
        container.find(6, [](std::shared_ptr<item> ptr) {
            check(!ptr, "T3: find of a missing key gives nothing");
        });
        std::vector<int> ids;
        container.for_each([&](const int key, const std::shared_ptr<item>& ptr) {
            ids.push_back(key);
            check(ptr && ptr->id() == 55, "T9: for_each gives the members");
        });
        container.with_lock([](map_t& map) { map.erase(5); });
        loop.run_for(5ms);
        check(ids == std::vector<int> {5}, "T9: for_each visited the member");
        container.size([](const std::size_t size) { check(size == 0, "T3: with_lock can still modify"); });
        loop.run_for(5ms);
    }

    // T4: the container takes an executor (thread_pool) and passes it to the objects; the io_context constructor is kept
    void test_executors() {
        const auto counters = std::make_shared<stats>();
        asio::thread_pool pool(2);
        {
            timed_container<map_t> container(asio::any_io_executor(pool.get_executor()));
            container.emplace<item>(7, 30ms, counters, 77);
            std::promise<std::shared_ptr<item>> promise;
            auto future = promise.get_future();
            container.find(7, [&](std::shared_ptr<item> ptr) { promise.set_value(std::move(ptr)); });
            check(future.wait_for(2s) == std::future_status::ready, "T4: the callback runs on the thread_pool");
            if (future.wait_for(0s) == std::future_status::ready) {
                const auto found = future.get();
                check(found && found->id() == 77, "T4: the object on a thread_pool container");
            }
            for (int i = 0; i < 200 && counters->timeout.load() == 0; ++i)
                std::this_thread::sleep_for(5ms);
            check(counters->timeout == 1, "T4: the timeout runs on the thread_pool");
        }
        pool.join();

        // The object with only an io_context& constructor still works when the container has an io_context
        test_loop loop;
        const auto legacy_counters = std::make_shared<stats>();
        // A container of legacy items is a different type; the old constructor is checked in its own container
        timed_container<std::unordered_map<int, std::shared_ptr<legacy_item>>> legacy(loop.ioc);
        legacy.emplace<legacy_item>(1, 25ms, legacy_counters, 91);
        std::shared_ptr<legacy_item> found_legacy;
        legacy.find(1, [&](std::shared_ptr<legacy_item> ptr) { found_legacy = std::move(ptr); });
        loop.run_for(5ms);
        check(found_legacy && found_legacy->id() == 91, "T4: legacy io_context constructor still works");
        loop.run_for(60ms);
        check(legacy_counters->timeout == 1, "T4: legacy object times out");
    }

    // T5: an exception from a hook goes to the handler and does not stop the loop
    void test_exception_handler() {
        test_loop loop;
        std::atomic<int> caught {0};
        timed_object::set_exception_handler([&](const std::exception_ptr error) {
            try {
                if (error) std::rethrow_exception(error);
            } catch (const std::runtime_error&) {
                ++caught;
            }
        });
        timed_container<std::unordered_map<int, std::shared_ptr<throwing_item>>> container(loop.ioc);
        const auto counters = std::make_shared<stats>();
        container.emplace<throwing_item>(1, 20ms, counters);
        loop.run_for(60ms);
        check(caught == 1 && counters->timeout == 1, "T5: a throwing on_timeout is caught");
        container.size([](const std::size_t size) { check(size == 0, "T5: the object is still removed"); });
        loop.run_for(5ms);

        const auto object = std::make_shared<throwing_item>(asio::any_io_executor(loop.ioc.get_executor()), counters);
        container.emplace(2, object, std::nullopt);
        loop.run_for(5ms);
        container.erase(2);
        loop.run_for(5ms);
        check(caught == 2 && counters->erase == 1, "T5: a throwing on_erase is caught");
        container.size([](const std::size_t size) { check(size == 0, "T5: erase after a throwing hook"); });
        loop.run_for(5ms);
        timed_object::set_exception_handler({});
    }

    // T6: hooks (clear + on_detach(container_id)), lifetime is the maximum of all
    void test_hooks_and_lifetime() {
        test_loop loop;
        timed_container<map_t> map(loop.ioc);
        timed_container<std::list<std::shared_ptr<item>>> list(loop.ioc);
        const auto counters = std::make_shared<stats>();
        const auto object = std::make_shared<item>(asio::any_io_executor(loop.ioc.get_executor()), counters, 1);
        map.emplace(1, object, 80ms);
        list.push_back(object, 250ms);
        loop.run_for(150ms);
        check(counters->timeout == 0, "T6: lifetime is the maximum, not the last one");
        bool in_map = false;
        map.contains(1, [&](const bool found) { in_map = found; });
        loop.run_for(5ms);
        check(in_map, "T6: the object is alive before the maximum lifetime");
        loop.run_for(150ms);
        check(counters->timeout == 1, "T6: the maximum lifetime expires");
        map.size([](const std::size_t size) { check(size == 0, "T6: erased from the map on timeout"); });
        list.size([](const std::size_t size) { check(size == 0, "T6: erased from the list on timeout"); });
        loop.run_for(5ms);

        // clear() of one container detaches the object; on_clear and on_detach(container_id) are called, the object
        // stays in the other container and does not time out
        const auto counters2 = std::make_shared<stats>();
        const auto shared = std::make_shared<item>(asio::any_io_executor(loop.ioc.get_executor()), counters2, 2);
        map.emplace(2, shared, 60ms);
        list.push_back(shared, 60ms);
        loop.run_for(5ms);
        map.clear();
        loop.run_for(5ms);
        check(counters2->clear == 1 && counters2->detach == 1 && counters2->last_detach != 0, "T6: clear gives on_clear and on_detach(id)");
        bool still_in_list = false;
        list.size([&](const std::size_t size) { still_in_list = size == 1; });
        loop.run_for(5ms);
        check(still_in_list, "T6: the object stays in the other container");
        loop.run_for(100ms);
        check(counters2->timeout == 1, "T6: the lifetime of the remaining container still expires");

        // erase through one of the containers calls on_erase, not on_timeout
        const auto counters3 = std::make_shared<stats>();
        const auto victim = std::make_shared<item>(asio::any_io_executor(loop.ioc.get_executor()), counters3, 3);
        map.emplace(3, victim, std::nullopt);
        loop.run_for(5ms);
        map.erase(3);
        loop.run_for(5ms);
        check(counters3->erase == 1 && counters3->timeout == 0, "T6: erase gives on_erase");
    }

    // T7: one timer and one queue per container
    void test_per_container_timer() {
        test_loop loop;
        using container_t = timed_container<map_t, timer_mode::per_container>;
        container_t container(loop.ioc);
        const auto counters = std::make_shared<stats>();
        container.emplace<item>(1, 30ms, counters, 1);
        container.emplace<item>(2, 80ms, counters, 2);
        loop.run_for(50ms);
        container.size([](const std::size_t size) { check(size == 1, "T7: the first deadline has fired"); });
        container.find(2, [](std::shared_ptr<item> ptr) { check(ptr && ptr->id() == 2, "T7: the second object lives"); });
        loop.run_for(5ms);
        loop.run_for(70ms);
        container.size([](const std::size_t size) { check(size == 0, "T7: the second deadline has fired"); });
        check(counters->timeout == 2, "T7: both timeouts are called");
        loop.run_for(5ms);

        // clear() removes the queued deadline: the detached object must not time out
        const auto counters2 = std::make_shared<stats>();
        container.emplace<item>(3, 40ms, counters2, 3);
        loop.run_for(5ms);
        container.clear();
        loop.run_for(70ms);
        check(counters2->timeout == 0 && counters2->clear == 1, "T7: clear() cancels the queued deadline");

        // insert_or_assign in the per_container mode
        const auto counters3 = std::make_shared<stats>();
        container.insert_or_assign<item>(4, 40ms, counters3, 4);
        loop.run_for(5ms);
        container.insert_or_assign<item>(4, 40ms, counters3, 5);
        loop.run_for(5ms);
        container.find(4, [](std::shared_ptr<item> ptr) { check(ptr && ptr->id() == 5, "T7: insert_or_assign"); });
        check(counters3->erase == 1, "T7: insert_or_assign destroys the old object");
        container.clear();
        loop.run_for(70ms);
        check(counters3->timeout == 0, "T7: the replaced object does not time out");
    }

    // T7: an object with its own executor (not the strand of the container) still gets its per-container deadline,
    // and stop_timer() cancels it without a race
    void test_per_container_external_executor() {
        test_loop loop;
        test_loop other_loop;
        using container_t = timed_container<map_t, timer_mode::per_container>;
        container_t container(loop.ioc);
        const auto counters = std::make_shared<stats>();

        const auto object = std::make_shared<item>(asio::any_io_executor(other_loop.ioc.get_executor()), counters, 1);
        container.emplace(1, object, 25ms);
        loop.run_for(60ms);     // the deadline has passed, but the executor of the object has not run yet
        check(counters->timeout == 0, "T7: an external object waits for its own executor");
        other_loop.run_for(10ms);
        loop.run_for(10ms);
        check(counters->timeout == 1, "T7: an external object on another executor still times out");
        container.size([&](const std::size_t size) { check(size == 0, "T7: the external object is removed"); });
        loop.run_for(5ms);

        const auto counters2 = std::make_shared<stats>();
        const auto stopped = std::make_shared<item>(asio::any_io_executor(other_loop.ioc.get_executor()), counters2, 2);
        container.emplace(2, stopped, 30ms);
        loop.run_for(5ms);
        stopped->stop_timer();
        other_loop.run_for(10ms);
        loop.run_for(50ms);
        bool found = false;
        container.contains(2, [&](const bool exists) { found = exists; });
        loop.run_for(5ms);
        check(found && counters2->timeout == 0, "T7: stop_timer on another executor cancels the per-container deadline");
    }

    // T7: clear() followed by a new insertion of the same externally-owned object does not lose the new binding
    void test_per_container_clear_and_reinsert() {
        test_loop loop;
        test_loop other_loop;
        using container_t = timed_container<map_t, timer_mode::per_container>;
        container_t container(loop.ioc);
        const auto counters = std::make_shared<stats>();
        const auto object = std::make_shared<item>(asio::any_io_executor(other_loop.ioc.get_executor()), counters, 1);
        container.emplace(1, object, 30ms);
        loop.run_for(5ms);
        container.clear();
        loop.run_for(5ms);
        container.emplace(1, object, 30ms);
        loop.run_for(5ms);
        other_loop.run_for(10ms);       // the old detach hook runs after the new insertion
        loop.run_for(60ms);             // the new deadline fires and requests the expiry on the object's executor
        other_loop.run_for(10ms);
        loop.run_for(10ms);
        check(counters->timeout == 1, "T7: clear + reinsert of an external object keeps the new deadline");
        bool found = true;
        container.contains(1, [&](const bool exists) { found = exists; });
        loop.run_for(5ms);
        check(!found, "T7: the reinserted object is removed by its timeout");
    }

    // T8: the container may be destroyed while its handlers are still queued
    void test_destroyed_container() {
        test_loop loop;
        const auto counters = std::make_shared<stats>();
        {
            auto container = std::make_unique<timed_container<map_t>>(loop.ioc);
            container->emplace<item>(1, 20ms, counters, 1);
            container->clear();
        }
        loop.run_for(60ms);
        check(counters->timeout == 0, "T8: queued handlers of a destroyed container are safe");
    }

    // T9: no Iterator typedefs
    template <typename C>
    concept has_iterator_typedefs = requires { typename C::Iterator; };
    template <typename C>
    concept has_const_iterator_typedefs = requires { typename C::ConstIterator; };
    static_assert(!has_iterator_typedefs<timed_container<map_t>>, "T9: no Iterator");
    static_assert(!has_const_iterator_typedefs<timed_container<map_t>>, "T9: no ConstIterator");

    void test_set_and_vector() {
        test_loop loop;
        const auto counters = std::make_shared<stats>();
        timed_container<std::vector<std::shared_ptr<item>>> vector(loop.ioc);
        vector.emplace_back<item>(25ms, counters, 1);
        vector.emplace_back<item>(std::nullopt, counters, 2);
        loop.run_for(60ms);
        vector.size([](const std::size_t size) { check(size == 1, "vector: the timed out element is gone"); });
        loop.run_for(5ms);
    }
}

int main() {
    test_map_duplicates();
    test_list();
    test_reads();
    test_executors();
    test_exception_handler();
    test_hooks_and_lifetime();
    test_per_container_timer();
    test_per_container_external_executor();
    test_per_container_clear_and_reinsert();
    test_destroyed_container();
    test_set_and_vector();
    if (failures == 0) std::cout << "all the timed tests have passed" << std::endl;
    return failures == 0 ? 0 : 1;
}