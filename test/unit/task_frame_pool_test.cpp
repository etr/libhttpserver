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

// FEATURE-v3-native-perf Stage 2.1: the task frame pool. Pins:
//   - a freed pool-class block is reused (LIFO) for the next same-class
//     allocation instead of hitting the heap;
//   - size classes isolate blocks: an allocation never receives a block
//     from another class, and oversize requests bypass the pool entirely;
//   - the retention bound holds: freeing past sixteen blocks per class
//     releases the excess to the heap, and retained bytes stay bounded;
//   - real task<T> coroutine frames route through the pool: a second
//     frame creation reuses the first one's recycled block;
//   - drain() releases every retained block;
//   - under sanitizers the pool bypasses itself (instrumented lanes keep
//     frame-lifetime detection), so the deep assertions are conditional.

#include <atomic>
#include <set>
#include <thread>
#include <vector>

#include <httpserver/concurrency/task.hpp>
#include <httpserver/detail/frame_pool.hpp>

#include "./littletest.hpp"

using httpserver::detail::task_frame_pool;
using httpserver::task;

static_assert(alignof(std::max_align_t) <= 16, "pool header must keep user blocks max-aligned");

LT_BEGIN_SUITE(task_frame_pool_suite)
    void set_up() {
        task_frame_pool::drain();
    }

    void tear_down() {
        task_frame_pool::drain();
    }
LT_END_SUITE(task_frame_pool_suite)

LT_BEGIN_AUTO_TEST(task_frame_pool_suite, freed_block_is_reused_lifo)
    if (!task_frame_pool::pooling_active()) return;  // sanitizer build: pool bypassed
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{0});
    void* first = task_frame_pool::allocate(240);
    task_frame_pool::deallocate_sized(first, 240);
    void* second = task_frame_pool::allocate(240);
    LT_CHECK_EQ(first, second);
    const auto stats = task_frame_pool::stats();
    LT_CHECK_EQ(stats.reused, std::size_t{1});
    task_frame_pool::deallocate_sized(second, 240);
    LT_ASSERT(task_frame_pool::drain() >= 1);
LT_END_AUTO_TEST(freed_block_is_reused_lifo)

LT_BEGIN_AUTO_TEST(task_frame_pool_suite, size_classes_isolate_and_oversize_bypasses)
    if (!task_frame_pool::pooling_active()) return;
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{0});
    void* small = task_frame_pool::allocate(100);
    void* large = task_frame_pool::allocate(300);
    LT_CHECK(small != large);
    task_frame_pool::deallocate_unsized(small);
    task_frame_pool::deallocate_sized(large, 300);
    // The next 300-byte request must receive the recycled 300-byte block,
    // never the smaller class's block.
    LT_CHECK_EQ(task_frame_pool::allocate(300), large);
    void* oversize = task_frame_pool::allocate(100000);
    task_frame_pool::deallocate_sized(oversize, 100000);
    const auto stats = task_frame_pool::stats();
    LT_CHECK(stats.direct >= 1);
    // A second oversize request must keep bypassing the pool; the heap is
    // free to hand back the same address, so routing is the assertion.
    task_frame_pool::deallocate_sized(task_frame_pool::allocate(100000), 100000);
    LT_CHECK(task_frame_pool::stats().direct >= stats.direct + 1);
    task_frame_pool::deallocate_unsized(task_frame_pool::allocate(240));
    task_frame_pool::deallocate_unsized(task_frame_pool::allocate(300));
    LT_ASSERT(task_frame_pool::drain() >= 2);
LT_END_AUTO_TEST(size_classes_isolate_and_oversize_bypasses)

LT_BEGIN_AUTO_TEST(task_frame_pool_suite, retention_bound_drops_past_sixteen_per_class)
    if (!task_frame_pool::pooling_active()) return;
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{0});
    void* blocks[24] = {};
    for (auto& block : blocks) block = task_frame_pool::allocate(240);
    for (auto& block : blocks) task_frame_pool::deallocate_sized(block, 240);
    const auto stats = task_frame_pool::stats();
    LT_CHECK_EQ(stats.retained, std::size_t{16});
    LT_CHECK_EQ(stats.dropped, std::size_t{8});
    LT_CHECK(stats.retained_bytes <= 16 * (240 + 16));
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{16});
LT_END_AUTO_TEST(retention_bound_drops_past_sixteen_per_class)

namespace {

task<void> empty_frame() { co_return; }

}  // namespace

LT_BEGIN_AUTO_TEST(task_frame_pool_suite, task_coroutine_frames_route_through_the_pool)
    if (!task_frame_pool::pooling_active()) return;
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{0});
    {
        task<void> first = empty_frame();
        LT_ASSERT(first.valid());
    }
    const auto after_first = task_frame_pool::stats();
    LT_CHECK(after_first.reused + after_first.fresh >= 1);
    {
        task<void> second = empty_frame();
        LT_ASSERT(second.valid());
    }
    const auto after_second = task_frame_pool::stats();
    LT_CHECK(after_second.reused >= after_first.reused + 1);
    LT_ASSERT(task_frame_pool::drain() >= 1);
LT_END_AUTO_TEST(task_coroutine_frames_route_through_the_pool)

LT_BEGIN_AUTO_TEST(task_frame_pool_suite, drain_releases_every_retained_block)
    if (!task_frame_pool::pooling_active()) return;
    void* one = task_frame_pool::allocate(100);
    void* two = task_frame_pool::allocate(100);
    void* three = task_frame_pool::allocate(600);
    task_frame_pool::deallocate_sized(one, 100);
    task_frame_pool::deallocate_sized(two, 100);
    task_frame_pool::deallocate_sized(three, 600);
    const auto held = task_frame_pool::stats();
    LT_CHECK_EQ(held.retained, std::size_t{3});
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{3});
    const auto drained = task_frame_pool::stats();
    LT_CHECK_EQ(drained.retained, std::size_t{0});
    LT_CHECK_EQ(drained.retained_bytes, std::size_t{0});
LT_END_AUTO_TEST(drain_releases_every_retained_block)

LT_BEGIN_AUTO_TEST(task_frame_pool_suite, concurrent_allocations_never_share_blocks)
    if (!task_frame_pool::pooling_active()) return;
    LT_ASSERT_EQ(task_frame_pool::drain(), std::size_t{0});
    // Sustained bursts with cross-thread frees: lanes allocate a full
    // retention bound each and free the PREVIOUS lane's blocks, so the free
    // list is handed between threads exactly the way the engine recycles
    // frames across workers. A lock that does not exclude lets two lanes
    // walk away with the same block; the uniqueness check per burst is the
    // tripwire, and the bursts give the race its window.
    constexpr int kLanes = 4;
    constexpr int kDepth = 16;
    constexpr int kBursts = 64;
    for (int burst = 0; burst < kBursts; ++burst) {
        std::vector<std::vector<void*>> lanes(kLanes);
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        for (int lane = 0; lane < kLanes; ++lane) {
            workers.emplace_back([&, lane] {
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                for (int i = 0; i < kDepth; ++i) lanes[lane].push_back(task_frame_pool::allocate(240));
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
            for (void* block : lanes[freer]) task_frame_pool::deallocate_unsized(block);
        }
    }
    LT_CHECK(task_frame_pool::stats().retained <= 16 * 5);
    LT_ASSERT(task_frame_pool::drain() >= 1);
LT_END_AUTO_TEST(concurrent_allocations_never_share_blocks)

LT_BEGIN_AUTO_TEST_ENV()
    AUTORUN_TESTS()
LT_END_AUTO_TEST_ENV()
