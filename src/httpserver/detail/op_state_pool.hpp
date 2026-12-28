/*
     This file is part of libhttpserver
     Copyright (C) 2011-2026 Sebastiano Merlino
     SPDX-License-Identifier: LGPL-2.1-or-later
*/
#if !defined(HTTPSERVER_COMPILATION)
#error "op_state_pool.hpp is internal."
#endif
#ifndef SRC_HTTPSERVER_DETAIL_OP_STATE_POOL_HPP_
#define SRC_HTTPSERVER_DETAIL_OP_STATE_POOL_HPP_

#include <cstddef>
#include <memory>

#include <httpserver/detail/io_operation.hpp>

namespace httpserver {
namespace detail {

// Snapshot of the pool's routing counters; the allocation paths update them
// with relaxed stores, so the values are telemetry, not synchronization.
struct op_state_pool_stats {
    std::size_t reused;           // allocations served from the free list
    std::size_t fresh;            // pool blocks carved from the heap
    std::size_t direct;           // oversize or sanitizer-bypassed requests
    std::size_t retained;         // blocks currently held for reuse
    std::size_t retained_bytes;
    std::size_t dropped;          // frees released to the heap past the bound
};

// Bounded reuse pool behind every op_state construction. The re-census
// (Stage 2.2) ranks the op-submission/wake complex as the next allocation
// site after the coroutine frames: each of the eight typed operations
// built one fused control-block+op_state block per construction and freed
// it at refcount zero. std::allocate_shared over op_state_pool_allocator
// keeps the shared_ptr contract exactly (recycling fires only when the
// last holder releases) while trading the heap round trip for two short
// locked critical sections, the same trade task_frame_pool made for
// coroutine frames. Blocks are one uniform size class — every op payload
// is inline in the op_state variant; requests above the class bypass to
// the heap so a platform whose allocate_shared layout exceeds the class
// stays correct (the routing counters say so). Under Address/Thread/
// MemorySanitizer the pool bypasses itself entirely: reused blocks would
// read as valid heap and mute op-lifetime detection.
class op_state_pool {
 public:
    // Inline: a constexpr member is implicitly inline and must not rely on
    // an out-of-line definition. Sanitizer builds bypass the pool entirely.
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

    static op_state_pool_stats stats() noexcept;

    // Releases every retained block; test teardown only.
    static std::size_t drain() noexcept;
};

// Shared free-list storage behind op_state_pool_allocator. Bytes carry the
// 16-byte routing header; pointers returned to callers are past it.
void* op_state_pool_allocate(std::size_t bytes) noexcept(false);
void op_state_pool_deallocate(void* pointer, std::size_t bytes) noexcept;

// std::allocator-compatible handle whose storage routes through the pool.
// Stateless: every instantiation shares the one free list, and rebinds
// (allocate_shared rebinds to its fused control-block type) land in the
// same place with the requested byte count.
template <class T>
class op_state_pool_allocator {
 public:
    using value_type = T;

    op_state_pool_allocator() noexcept = default;
    template <class U>
    op_state_pool_allocator(const op_state_pool_allocator<U>&) noexcept {}

    T* allocate(std::size_t n) {
        return static_cast<T*>(op_state_pool_allocate(n * sizeof(T)));
    }

    void deallocate(T* pointer, std::size_t n) noexcept {
        op_state_pool_deallocate(pointer, n * sizeof(T));
    }

    template <class U>
    friend bool operator==(const op_state_pool_allocator<T>&,
                           const op_state_pool_allocator<U>&) noexcept {
        return true;
    }
    template <class U>
    friend bool operator!=(const op_state_pool_allocator<T>&,
                           const op_state_pool_allocator<U>&) noexcept {
        return false;
    }
};

// The seam the eight typed operation constructors call in place of
// std::make_shared<op_state>: one allocate_shared over the pool.
std::shared_ptr<op_state> allocate_op_state(io_op_kind kind,
                                            io_connection_owner* owner,
                                            std::uint64_t connection,
                                            op_payload payload);

}  // namespace detail
}  // namespace httpserver
#endif  // SRC_HTTPSERVER_DETAIL_OP_STATE_POOL_HPP_
