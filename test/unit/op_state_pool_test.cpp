/*
     This file is part of libhttpserver
     Copyright (C) 2011-2026 Sebastiano Merlino

     This library is free software; you can redistribute it and/or
     modify it under the terms of the GNU Lesser General Public
     License as published by the Free Software Foundation; either
     version 2.1 of the License, or (at your option) any later version.

     This library is distributed in the hope that it will be useful,
     but WITHOUT ANY WARRANTY; without even the implied warranty of
     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
     Lesser General Public License for more details.

     You should have received a copy of the GNU Lesser General Public
     License along with this library; if not, write to the Free Software
     Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
     02110-1301 USA
*/

// Stage 2.2: the op_state pool. Pins:
//   - a destroyed op's fused control-block+state block is recycled for
//     the next op construction instead of hitting the heap;
//   - every typed operation kind routes through the pool;
//   - the shared_ptr contract gates recycling: extra holders keep the
//     block alive, and only the last release returns it;
//   - the retention bound holds: freeing past sixty-four blocks releases
//     the excess to the heap;
//   - requests above the size class bypass the pool to the heap;
//   - drain() releases every retained block;
//   - under sanitizers the pool bypasses itself (instrumented lanes keep
//     op-lifetime detection), so the deep assertions are conditional.

#include <atomic>
#include <memory>
#include <set>
#include <thread>
#include <vector>

#include <httpserver/concurrency/task.hpp>
#include <httpserver/detail/io_connection_owner.hpp>
#include <httpserver/detail/io_operation.hpp>
#include <httpserver/detail/op_state_pool.hpp>

#include "./littletest.hpp"

using httpserver::manual_executor;
using httpserver::detail::allocate_op_state;
using httpserver::detail::io_connection_owner;
using httpserver::detail::io_op_kind;
using httpserver::detail::op_state;
using httpserver::detail::op_state_pool;
using httpserver::detail::op_state_pool_allocator;
using httpserver::detail::op_state_pool_stats;
using httpserver::detail::wake_operation;

static_assert(alignof(std::max_align_t) <= 16, "pool header must keep user blocks max-aligned");

namespace {

op_state_pool_stats pool_delta(const op_state_pool_stats& before,
                              const op_state_pool_stats& after) {
    return op_state_pool_stats{after.reused - before.reused, after.fresh - before.fresh,
                               after.direct - before.direct, after.retained,
                               after.retained_bytes, after.dropped - before.dropped};
}

}  // namespace

LT_BEGIN_SUITE(op_state_pool_suite)
    manual_executor ex;
    io_connection_owner owner{ex};

    void set_up() {
        op_state_pool::drain();
    }

    void tear_down() {
        op_state_pool::drain();
    }
LT_END_SUITE(op_state_pool_suite)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, op_state_round_trip_recycles_the_block)
    if (!op_state_pool::pooling_active()) return;  // sanitizer build: pool bypassed
    const auto before = op_state_pool::stats();
    {
        wake_operation first(owner, 1);
        LT_ASSERT(first.state() != nullptr);
    }
    const auto built = pool_delta(before, op_state_pool::stats());
    LT_CHECK(built.fresh + built.reused >= 1);
    {
        wake_operation second(owner, 1);
        LT_ASSERT(second.state() != nullptr);
    }
    const auto after_second = op_state_pool::stats();
    // The second construction must be served by the block the first
    // released at refcount zero.
    LT_CHECK(after_second.reused > 0);
    LT_ASSERT(op_state_pool::drain() >= 1);
LT_END_AUTO_TEST(op_state_round_trip_recycles_the_block)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, all_op_kinds_route_through_the_pool)
    if (!op_state_pool::pooling_active()) return;
    const auto before = op_state_pool::stats();
    std::byte buffer[8] = {};
    {
        httpserver::detail::accept_operation accept_op(owner, 0);
        httpserver::detail::read_operation read_op(owner, 1, std::span<std::byte>(buffer));
        httpserver::detail::write_operation write_op(owner, 1, std::span<const std::byte>(buffer, 4));
        httpserver::detail::udp_receive_operation udp_receive(owner, 2, 16);
        httpserver::detail::udp_send_operation udp_send(owner, 2, std::span<const std::byte>(buffer, 1), {});
        httpserver::detail::timer_operation timer_op(owner, 1, std::chrono::steady_clock::now());
        wake_operation wake_op(owner, 1);
        httpserver::detail::cancel_operation cancel_op(owner, 1, wake_op);
        LT_CHECK(accept_op.state() && read_op.state() && write_op.state());
        LT_CHECK(udp_receive.state() && udp_send.state() && timer_op.state());
        LT_CHECK(wake_op.state() && cancel_op.state());
    }
    const auto served = pool_delta(before, op_state_pool::stats());
    // Eight constructions, every one pool-served (no kind may bypass).
    LT_CHECK(served.fresh + served.reused >= 8);
    LT_CHECK(served.direct == 0);
    LT_ASSERT(op_state_pool::drain() >= 1);
LT_END_AUTO_TEST(all_op_kinds_route_through_the_pool)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, shared_ptr_holders_gate_recycling)
    if (!op_state_pool::pooling_active()) return;
    const auto before = op_state_pool::stats();
    std::shared_ptr<op_state> held;
    {
        wake_operation op(owner, 1);
        held = op.state();
    }
    // The handle is gone but `held` keeps the refcount above zero: the
    // block must not have been served to anyone yet.
    const auto while_held = op_state_pool::stats();
    LT_CHECK(while_held.reused == before.reused);
    held.reset();
    {
        wake_operation next(owner, 1);
        LT_ASSERT(next.state() != nullptr);
    }
    // Only the LAST release returns the block to the pool.
    LT_CHECK(op_state_pool::stats().reused > before.reused);
    LT_ASSERT(op_state_pool::drain() >= 1);
LT_END_AUTO_TEST(shared_ptr_holders_gate_recycling)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, retention_bound_drops_past_sixty_four)
    if (!op_state_pool::pooling_active()) return;
    LT_ASSERT_EQ(op_state_pool::drain(), std::size_t{0});
    // Hold every block live at once: sequential churn would pop each freed
    // block for the next construction and never build retention.
    {
        std::vector<wake_operation> ops;
        ops.reserve(80);
        for (int i = 0; i < 80; ++i) ops.emplace_back(owner, 1);
    }
    const auto stats = op_state_pool::stats();
    LT_CHECK_EQ(stats.retained, std::size_t{64});
    LT_CHECK_EQ(stats.dropped, std::size_t{16});
    LT_ASSERT_EQ(op_state_pool::drain(), std::size_t{64});
LT_END_AUTO_TEST(retention_bound_drops_past_sixty_four)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, oversize_requests_bypass_to_the_heap)
    if (!op_state_pool::pooling_active()) return;
    op_state_pool_allocator<std::byte> allocator;
    const auto before = op_state_pool::stats();
    void* huge = allocator.allocate(1 << 20);
    allocator.deallocate(static_cast<std::byte*>(huge), 1 << 20);
    // Small requests stay in the class; the oversize one must route around.
    void* small = allocator.allocate(8);
    allocator.deallocate(static_cast<std::byte*>(small), 8);
    const auto after = op_state_pool::stats();
    LT_CHECK_EQ(after.direct, before.direct + 1);
    LT_ASSERT(op_state_pool::drain() >= 0);
LT_END_AUTO_TEST(oversize_requests_bypass_to_the_heap)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, concurrent_lanes_never_share_blocks)
    if (!op_state_pool::pooling_active()) return;
    // Sustained bursts with cross-thread frees, the shape the engine
    // recycles ops in: lanes allocate a full retention bound each and
    // free the PREVIOUS lane's blocks. The per-burst uniqueness check is
    // the tripwire a lock that does not exclude would trip, and the
    // shared_ptr end-to-end lanes exercise allocate_shared's control
    // block against the same free list.
    constexpr int kLanes = 4;
    constexpr int kDepth = 16;
    constexpr int kBursts = 64;
    for (int burst = 0; burst < kBursts; ++burst) {
        std::vector<std::vector<void*>> lanes(kLanes);
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        for (int lane = 0; lane < kLanes; ++lane) {
            workers.emplace_back([&, lane] {
                op_state_pool_allocator<std::byte> allocator;
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                for (int i = 0; i < kDepth; ++i) {
                    lanes[lane].push_back(allocator.allocate(64));
                }
            });
        }
        go.store(true, std::memory_order_release);
        for (auto& worker : workers) worker.join();
        std::set<void*> unique;
        for (int lane = 0; lane < kLanes; ++lane) {
            for (void* block : lanes[lane]) LT_CHECK(unique.insert(block).second);
        }
        LT_CHECK_EQ(unique.size(), std::size_t(kLanes * kDepth));
        for (int lane = 0; lane < kLanes; ++lane) {
            const int freer = (lane + 1) % kLanes;
            op_state_pool_allocator<std::byte> allocator;
            for (void* block : lanes[freer]) allocator.deallocate(static_cast<std::byte*>(block), 64);
        }
    }
    // End-to-end: real op constructions racing across threads.
    for (int burst = 0; burst < 16; ++burst) {
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        for (int lane = 0; lane < kLanes; ++lane) {
            workers.emplace_back([&, lane] {
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                for (int i = 0; i < kDepth; ++i) {
                    wake_operation op(owner, static_cast<std::uint64_t>(lane + 1));
                }
            });
        }
        go.store(true, std::memory_order_release);
        for (auto& worker : workers) worker.join();
    }
    LT_CHECK(op_state_pool::stats().retained <= 64);
    LT_ASSERT(op_state_pool::drain() >= 1);
LT_END_AUTO_TEST(concurrent_lanes_never_share_blocks)

LT_BEGIN_AUTO_TEST(op_state_pool_suite, drain_releases_every_retained_block)
    if (!op_state_pool::pooling_active()) return;
    {
        wake_operation one(owner, 1);
        wake_operation two(owner, 1);
        httpserver::detail::timer_operation three(owner, 1, std::chrono::steady_clock::now());
    }
    const auto held = op_state_pool::stats();
    LT_CHECK_EQ(held.retained, std::size_t{3});
    LT_ASSERT_EQ(op_state_pool::drain(), std::size_t{3});
    const auto drained = op_state_pool::stats();
    LT_CHECK_EQ(drained.retained, std::size_t{0});
    LT_CHECK_EQ(drained.retained_bytes, std::size_t{0});
LT_END_AUTO_TEST(drain_releases_every_retained_block)

LT_BEGIN_AUTO_TEST_ENV()
    AUTORUN_TESTS()
LT_END_AUTO_TEST_ENV()
