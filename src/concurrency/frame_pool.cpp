/*
     This file is part of libhttpserver
     Copyright (C) 2011-2026 Sebastiano Merlino
     SPDX-License-Identifier: LGPL-2.1-or-later
*/
#include <httpserver/detail/frame_pool.hpp>

#include <atomic>
#include <new>
#include <thread>

namespace httpserver {
namespace detail {
namespace {

// 16 bytes keeps the user block max_align'd and leaves room for the class
// index plus the free-list link in the header of a retained block.
constexpr std::size_t kHeader = 16;
constexpr std::size_t kClassCount = 5;    // usable blocks: 240, 496, 1008, 2032, 4080 bytes
constexpr std::size_t kRetainPerClass = 16;

std::size_t class_for(std::size_t usable) noexcept {
    for (std::size_t index = 0; index < kClassCount; ++index) {
        if (usable <= ((std::size_t(1) << (8 + index)) - kHeader)) return index;
    }
    return static_cast<std::size_t>(-1);
}

std::size_t class_capacity(std::size_t index) noexcept {
    return (std::size_t(1) << (8 + index)) - kHeader;
}

struct block_header {
    std::size_t class_index;
    void* next;
};

// One slot per size class: a singly linked free list plus the retained
// count, guarded by a spin lock whose critical sections are two stores.
// The retained-byte bound is derived per class from its capacity so the
// five slots together hold at most ~127 KiB for reuse.
struct class_slot {
    std::atomic_flag gate{};
    block_header* head = nullptr;
    std::size_t retained = 0;
};
class_slot slots[kClassCount];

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

void retain(class_slot& slot, block_header* block) noexcept {
    while (slot.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    const std::size_t bound = kRetainPerClass;
    if (slot.retained < bound) {
        block->next = slot.head;
        slot.head = block;
        ++slot.retained;
    } else {
        release_to_heap(block);
        counter_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    slot.gate.clear(std::memory_order_release);
}

}  // namespace

void* task_frame_pool::allocate(std::size_t size) {
    if (size == 0) size = 1;
    const std::size_t index = class_for(size);
    if (index == static_cast<std::size_t>(-1) || !pooling_active()) {
        counter_direct.fetch_add(1, std::memory_order_relaxed);
        void* raw = ::operator new(size + kHeader);
        block_header* block = static_cast<block_header*>(raw);
        block->class_index = static_cast<std::size_t>(-1);
        return user_of(block);
    }
    class_slot& slot = slots[index];
    while (slot.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    block_header* block = slot.head;
    if (block != nullptr) {
        slot.head = static_cast<block_header*>(block->next);
        --slot.retained;
        slot.gate.clear(std::memory_order_release);
        counter_reused.fetch_add(1, std::memory_order_relaxed);
    } else {
        slot.gate.clear(std::memory_order_release);
        block = static_cast<block_header*>(::operator new(class_capacity(index) + kHeader));
        counter_fresh.fetch_add(1, std::memory_order_relaxed);
    }
    block->class_index = index;
    return user_of(block);
}

void task_frame_pool::deallocate_sized(void* pointer, std::size_t size) noexcept {
    static_cast<void>(size);  // the header routes both deallocation forms
    deallocate_unsized(pointer);
}

void task_frame_pool::deallocate_unsized(void* pointer) noexcept {
    if (pointer == nullptr) return;
    block_header* block = block_of(pointer);
    if (block->class_index == static_cast<std::size_t>(-1) || !pooling_active()) {
        release_to_heap(block);
        return;
    }
    retain(slots[block->class_index], block);
}

frame_pool_stats task_frame_pool::stats() noexcept {
    frame_pool_stats result{};
    result.reused = counter_reused.load(std::memory_order_relaxed);
    result.fresh = counter_fresh.load(std::memory_order_relaxed);
    result.direct = counter_direct.load(std::memory_order_relaxed);
    result.dropped = counter_dropped.load(std::memory_order_relaxed);
    for (class_slot& slot : slots) {
        while (slot.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
        result.retained += slot.retained;
        result.retained_bytes += slot.retained * (class_capacity(static_cast<std::size_t>(&slot - slots)) + kHeader);
        slot.gate.clear(std::memory_order_release);
    }
    return result;
}

std::size_t task_frame_pool::drain() noexcept {
    std::size_t released = 0;
    for (class_slot& slot : slots) {
        while (slot.gate.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
        while (slot.head != nullptr) {
            block_header* block = slot.head;
            slot.head = static_cast<block_header*>(block->next);
            release_to_heap(block);
            --slot.retained;
            ++released;
        }
        slot.gate.clear(std::memory_order_release);
    }
    return released;
}

// The seam task.hpp declares beside its promise operators: the public header
// cannot include the internal pool header, so the operators forward here.
void* task_frame_allocate(std::size_t size) {
    return task_frame_pool::allocate(size);
}

void task_frame_deallocate_sized(void* pointer, std::size_t size) noexcept {
    task_frame_pool::deallocate_sized(pointer, size);
}

void task_frame_deallocate_unsized(void* pointer) noexcept {
    task_frame_pool::deallocate_unsized(pointer);
}

}  // namespace detail
}  // namespace httpserver
