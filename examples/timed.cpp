// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Timed objects: an object removes itself from its containers when its lifetime is over.
// Links a single target: ashprenger::timed (it brings the Boost.Asio headers).

#include <ashprenger/containers/timed.hpp>

#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <unordered_map>

namespace {
    // A reply of a server: the container does not own the object, the owner is the shared_ptr
    class reply : public ashprenger::timed_object {
    public:
        reply(boost::asio::io_context& ioc, const int id) : timed_object(ioc), id_(id) {}

        [[nodiscard]] int id() const noexcept { return id_; }

    protected:
        void on_timeout() override { std::cout << "reply " << id_ << ": the lifetime is over\n"; }
        void on_erase() override { std::cout << "reply " << id_ << ": erased, the object is detached\n"; }

    private:
        int id_;
    };
}

int main() {
    boost::asio::io_context ioc;
    // The steps of the demo are separated by run_for() calls: the work guard keeps the loop from stopping between them
    auto work = boost::asio::make_work_guard(ioc);

    ashprenger::timed_container<std::unordered_map<int, std::shared_ptr<reply>>> replies(ioc);

    // with_lock() gives the function the container itself, on the strand of the container
    const auto print_size = [](const auto& container) {
        std::cout << "in the container: " << container.size() << '\n';
    };

    // key 1 lives 100 ms, key 2 lives until it is erased (nullopt). The element itself appears in the container later:
    // emplace() only posts the insertion to the strand of the container
    replies.emplace<reply>(1, std::chrono::milliseconds(100), 1);
    replies.emplace<reply>(2, std::nullopt, 2);

    ioc.run_for(std::chrono::milliseconds(50));
    replies.with_lock(print_size);
    ioc.run_for(std::chrono::milliseconds(10));     // 2

    replies.erase(2);                               // on_erase() of key 2, then the element is gone
    ioc.run_for(std::chrono::milliseconds(150));    // the timer of key 1 fires: on_timeout() and the object is removed
    replies.with_lock(print_size);
    ioc.run_for(std::chrono::milliseconds(10));     // 0

    return 0;
}