/*
     This file is part of libhttpserver
     Copyright (C) 2011-2026 Sebastiano Merlino
     SPDX-License-Identifier: LGPL-2.1-or-later
*/
#if !defined(HTTPSERVER_COMPILATION)
#error "frame_pool.hpp is internal."
#endif
#ifndef SRC_HTTPSERVER_DETAIL_FRAME_POOL_HPP_
#define SRC_HTTPSERVER_DETAIL_FRAME_POOL_HPP_

#include <cstddef>

namespace httpserver {
namespace detail {

// Snapshot of the pool's routing counters; the allocation paths update them
// with relaxed stores, so the values are telemetry, not synchronization.
struct frame_pool_stats {
    std::size_t reused;           // allocations served from the free lists
    std::size_t fresh;            // pool-class allocations carved from the heap
    std::size_t direct;           // oversize or sanitizer-bypassed allocations
    std::size_t retained;         // blocks currently held for reuse
    std::size_t retained_bytes;
    std::size_t dropped;          // frees released to the heap past the bound
};

// Bounded reuse pool behind task<T>::promise_type's frame allocation. The
// per-request actor chain allocates ~10 heap frames per request; this pool
// recycles them through five power-of-two size classes with a fixed
// retention bound per class, trading the malloc/free round trips for two
// short locked critical sections. Retained memory stays capped well under
// the warm-RSS growth budget (16 blocks per class, ~127 KiB worst case).
// Blocks above the largest class bypass the pool. Every block carries a
// 16-byte header so the unsized destruction path routes as reliably as the
// sized one. Under Address/Thread/MemorySanitizer the pool bypasses itself
// entirely: reused blocks would read as valid heap to the sanitizer and
// mute frame-lifetime detection, so instrumented lanes keep full fidelity.
class task_frame_pool {
 public:
    // Inline: a constexpr member is implicitly inline and must not rely on an
    // out-of-line definition. Sanitizer builds bypass the pool entirely —
    // reused blocks would read as valid heap and mute frame detection.
    static constexpr bool pooling_active() noexcept {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
        return false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
        return false;
#endif
#endif
        return true;
    }

    // promise_type::operator new. May propagate bad_alloc from the heap.
    static void* allocate(std::size_t size);

    // Sized and unsized frame deallocations; both must tolerate any block
    // the allocator returned, including a mid-construction failure.
    static void deallocate_sized(void* pointer, std::size_t size) noexcept;
    static void deallocate_unsized(void* pointer) noexcept;

    static frame_pool_stats stats() noexcept;

    // Releases every retained block; test teardown only.
    static std::size_t drain() noexcept;
};

}  // namespace detail
}  // namespace httpserver
#endif  // SRC_HTTPSERVER_DETAIL_FRAME_POOL_HPP_
