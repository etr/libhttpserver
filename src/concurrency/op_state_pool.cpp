/*
     This file is part of libhttpserver
     Copyright (C) 2011-2026 Sebastiano Merlino
     SPDX-License-Identifier: LGPL-2.1-or-later
*/
#include <httpserver/detail/op_state_pool.hpp>

#include <atomic>
#include <memory>
#include <new>
#include <thread>
#include <utility>

namespace httpserver {
namespace detail {
namespace {

// 16 bytes keeps the user block max_align'd and leaves room for the size
// plus the free-list link in the header of a retained block.
constexpr std::size_t kHeader = 16;

// One uniform class: every op payload is inline in the op_state variant, so
// the fused allocate_shared request is sizeof(op_state) plus the control
// block, which fits the headroom with room for platform variance. A platform
// whose layout exceeds the class bypasses the pool through the same
// routing counters the unit suite pins.
constexpr std::size_t kBlockBytes = (sizeof(op_state) + 96 + 15) & ~std::size_t{15};

constexpr std::size_t kRetainBound = 64;

struct block_header {
    std::size_t bytes;
    void* next;
};

// The one free list: a singly linked list of retained blocks guarded by a
// spin lock whose critical sections are two stores. The retained-byte bound
// is the block count times kBlockBytes (~a few KiB), far under the warm-RSS
// growth budget.
struct free_list {
    std::atomic_flag gate{};
    block_header* head = nullptr;
    std::size_t retained = 0;
};
free_list pool;

std::atomic<std::size_t> counter_reused{0};
std::atomic<std::size_t> counter_fresh{0};
std::atomic<std::size_t> counter_direct{0};
std::atomic<std::size_t> counter_dropped{0};

block_header* block_of(void* user) noexcept {
    return reinterpret_cast<block_header*>(static_cast<std::byte*>(user) - kHeader);
}

void* user_of(block_header* block) noexcept {
    return reinterpret_cast<std::byte*>(block) + kHeader;
}

void release_to_heap(block_header* block) noexcept {
    ::operator delete(block);
}

}  // namespace

void* op_state_pool_allocate(std::size_t bytes) {
    if (bytes == 0) bytes = 1;
    if (bytes + kHeader > kBlockBytes || !op_state_pool::pooling_active()) {
        counter_direct.fetch_add(1, std::memory_order_relaxed);
        block_header* block = static_cast<block_header*>(::operator new(bytes + kHeader));
        block->bytes = 0;  // direct block: no pool routing on deallocate
        return user_of(block);
    }
    while (pool.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    block_header* block = pool.head;
    if (block != nullptr) {
        pool.head = static_cast<block_header*>(block->next);
        --pool.retained;
        pool.gate.clear(std::memory_order_release);
        counter_reused.fetch_add(1, std::memory_order_relaxed);
    } else {
        pool.gate.clear(std::memory_order_release);
        block = static_cast<block_header*>(::operator new(kBlockBytes));
        counter_fresh.fetch_add(1, std::memory_order_relaxed);
    }
    block->bytes = bytes;
    return user_of(block);
}

void op_state_pool_deallocate(void* pointer, std::size_t bytes) noexcept {
    if (pointer == nullptr) return;
    block_header* block = block_of(pointer);
    if (block->bytes == 0 || !op_state_pool::pooling_active()) {
        release_to_heap(block);
        return;
    }
    static_cast<void>(bytes);  // the header routes the deallocation
    while (pool.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    if (pool.retained < kRetainBound) {
        block->next = pool.head;
        pool.head = block;
        ++pool.retained;
        pool.gate.clear(std::memory_order_release);
    } else {
        pool.gate.clear(std::memory_order_release);
        release_to_heap(block);
        counter_dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

op_state_pool_stats op_state_pool::stats() noexcept {
    op_state_pool_stats result{};
    result.reused = counter_reused.load(std::memory_order_relaxed);
    result.fresh = counter_fresh.load(std::memory_order_relaxed);
    result.direct = counter_direct.load(std::memory_order_relaxed);
    result.dropped = counter_dropped.load(std::memory_order_relaxed);
    while (pool.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    result.retained = pool.retained;
    result.retained_bytes = pool.retained * kBlockBytes;
    pool.gate.clear(std::memory_order_release);
    return result;
}

std::size_t op_state_pool::drain() noexcept {
    std::size_t released = 0;
    while (pool.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    while (pool.head != nullptr) {
        block_header* block = pool.head;
        pool.head = static_cast<block_header*>(block->next);
        release_to_heap(block);
        --pool.retained;
        ++released;
    }
    pool.gate.clear(std::memory_order_release);
    return released;
}

// The seam io_operation.cpp calls in place of std::make_shared<op_state>:
// allocate_shared keeps the fused control block and the shared_ptr lifetime
// contract intact, while the storage routes through the pool.
std::shared_ptr<op_state> allocate_op_state(io_op_kind kind,
                                            io_connection_owner* owner,
                                            std::uint64_t connection,
                                            op_payload payload) {
    return std::allocate_shared<op_state>(op_state_pool_allocator<std::byte>{},
                                          kind, owner, connection, std::move(payload));
}

}  // namespace detail
}  // namespace httpserver
