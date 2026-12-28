/* Copyright (C) 2026 Sebastiano Merlino; SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef TEST_UNIT_IO_UDP_BACKEND_CONTRACT_HPP_
#define TEST_UNIT_IO_UDP_BACKEND_CONTRACT_HPP_
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>
#include <memory>
#include <httpserver/detail/io_connection_owner.hpp>
#include <httpserver/detail/io_poll_backend.hpp>
#include <httpserver/detail/io_kqueue_backend.hpp>
#include <httpserver/detail/io_epoll_backend.hpp>
#include <httpserver/detail/io_iocp_backend.hpp>

namespace io_udp_contract {
namespace hd = httpserver::detail;
namespace ps = hd::pollsys;
namespace hh = httpserver::http;
inline ps::native_socket_t udp_socket(int family = AF_INET, bool wildcard = false) {
#if defined(_WIN32)
    ps::ensure_winsock();
#endif
    auto socket = ::socket(family, SOCK_DGRAM, 0);
    sockaddr_storage address{};
    ps::fill_listener_address(family == AF_INET ? (wildcard ? "0.0.0.0" : "127.0.0.1")
        : (wildcard ? "::" : "::1"), 0, address);
    if (::bind(socket, reinterpret_cast<sockaddr*>(&address),
        family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6)) != 0) {
        ps::close_socket(socket);
        return ps::k_invalid_socket;
    }
    ps::set_nonblocking(socket, true);
    return socket;
}
inline hd::datagram_endpoint endpoint(ps::native_socket_t socket) {
    sockaddr_storage address{};
#if defined(_WIN32)
    int length = sizeof(address);
#else
    socklen_t length = sizeof(address);
#endif
    ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length);
    hd::datagram_endpoint result;
    ps::fill_peer(address, result.peer);
    return result;
}
template<class Backend>
bool wildcard_destination_contract(int family) {
    httpserver::manual_executor ex;
    hd::io_connection_owner owner(ex);
    Backend backend;
    auto listener = udp_socket(family, true), sender = udp_socket(family);
    if (listener == ps::k_invalid_socket || sender == ps::k_invalid_socket) {
        ps::close_socket(listener);
        ps::close_socket(sender);
        return false;
    }
    auto destination = endpoint(listener);
    destination.peer.address = *httpserver::net::parse_address(family == AF_INET ? "127.0.0.1" : "::1");
    backend.adopt_datagram(1, listener);
    backend.adopt_datagram(2, sender);
    const std::byte payload[]{std::byte{42}};
    hd::udp_receive_operation receive(owner, 1, sizeof(payload));
    hd::udp_send_operation send(owner, 2, payload, destination);
    receive.submit(backend);
    send.submit(backend);
    // 30s completion deadline: ops complete in ~1-90ms (40ms typical,
    // 70-90ms measured under 6-spinner 2-CPU load), but the acceptance VM
    // lanes run the whole `gmake check -j2` roll on a 2-vCPU QEMU guest
    // whose starvation tail exceeds a 3s budget AND a 10s one — ledger:
    // PR #386 attempt 1 (tls-no, 3s) and attempt 2 (tls-yes, 3s) each
    // burned exactly one wait in native_message_metadata_and_lifecycle
    // while the same call passed the other leg in 40.77ms, and PR #388's
    // roll burned the full widened 10,036ms on the tls-yes leg while the
    // tls-no leg passed and the same roll's op_state_pool suite was green
    // on the same VM — the stall window matches the roll's own by-design
    // spinner tests (connection_engine's 10s body-idle, the 8s chaos and
    // race suites), which under -j2 consume both vCPUs for their whole
    // runtime while the managed completion thread waits for a slice. The
    // 30s bound clears every neighbor window in the roll. Completion
    // semantics unchanged: an op that never arrives still fails.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while ((!receive.state()->applied() || !send.state()->applied()) && std::chrono::steady_clock::now() < deadline) {
        ex.run_pending();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto result = receive.state()->stored_result();
    const bool okay = receive.state()->applied() && send.state()->applied()
        && send.state()->stored_result().code == hh::outcome_code::ok
        && result.code == hh::outcome_code::ok && result.datagram
        && result.datagram->local && result.datagram->local->peer == destination.peer
        && result.datagram->interface_index && *result.datagram->interface_index != 0;
    backend.close();
    ex.run_pending();
    return okay;
}
template<class Backend>
bool udp_contract(int family = AF_INET) {
    httpserver::manual_executor ex;
    hd::io_connection_owner owner(ex);
    Backend backend;
    auto a = udp_socket(family), b = udp_socket(family);
    if (a == ps::k_invalid_socket || b == ps::k_invalid_socket) return false;
    const auto peer = endpoint(b), local = endpoint(a);
    backend.adopt_datagram(1, a);
    backend.adopt_datagram(2, b);
    auto wait = [&](const auto& state) {
        // Same 30s bound as the wildcard contract above: the managed
        // dispatch thread must be scheduled to complete an op, and the
        // acceptance VM lanes can starve it for a whole -j2 neighbor's
        // runtime. On expiry, decompose the stall for the platform lanes:
        // five occurrences burned full budgets on the freebsd acceptance
        // VM while every other op ran milliseconds, and no decomposition
        // has ever been captured there.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!state->applied() && std::chrono::steady_clock::now() < deadline) {
            ex.run_pending();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!state->applied()) {
            const auto before = backend.poll_iterations();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            std::cout << "udp contract stall: kind="
                      << static_cast<int>(state->kind())
                      << " connection=" << state->connection()
                      << " sequence=" << state->sequence()
                      << "; pending=" << backend.pending_count()
                      << "; iterations " << before << "->"
                      << backend.poll_iterations() << std::endl;
        }
        return state->applied();
    };
    bool okay = true;
    std::vector<std::byte> bytes(3, std::byte{42});
    for (auto size : {std::size_t{3}, std::size_t{0}, std::size_t{3}}) {
        std::shared_ptr<hd::op_state> received;
        {
            hd::udp_receive_operation receive(owner, 2, 3);
            received = receive.state();
            receive.submit(backend);
        }
        {
            hd::udp_send_operation send(owner, 1, std::span(bytes).first(size), peer);
            bytes[0] = std::byte{99};
            send.submit(backend);
            bytes[0] = std::byte{42};
            okay &= wait(send.state()) && send.state()->stored_result().code == hh::outcome_code::ok;
        }
        okay &= wait(received);
        if (!received->applied()) break;
        auto result = received->stored_result();
        okay &= result.code == hh::outcome_code::ok && result.transferred == size;
        okay &= result.datagram && result.datagram->bytes.size() == size;
        if (result.datagram) {
            if (size != 0) okay &= result.datagram->bytes.front() == std::byte{42};
            okay &= result.datagram->peer.peer == local.peer && result.datagram->socket_id == 2;
            okay &= result.datagram->local && result.datagram->local->peer == peer.peer;
            okay &= result.datagram->received_at != std::chrono::steady_clock::time_point{};
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__linux__)
            okay &= result.datagram->interface_index.has_value();
#endif
        }
    }
    hd::udp_receive_operation zero_capacity(owner, 2, 0);
    hd::udp_send_operation zero_send(owner, 1, {}, peer);
    zero_capacity.submit(backend);
    zero_send.submit(backend);
    okay &= wait(zero_capacity.state()) && zero_capacity.state()->stored_result().code == hh::outcome_code::ok;
    hd::udp_receive_operation zero_truncated(owner, 2, 0);
    hd::udp_send_operation nonempty_send(owner, 1, std::span(bytes).first(1), peer);
    zero_truncated.submit(backend);
    nonempty_send.submit(backend);
    okay &= wait(zero_truncated.state()) && zero_truncated.state()->stored_result().code == hh::outcome_code::limit_exceeded;
    hd::udp_receive_operation first(owner, 2, 3), second(owner, 2, 3);
    first.submit(backend);
    second.submit(backend);
    hd::udp_send_operation first_send(owner, 1, std::span(bytes).first(2), peer);
    hd::udp_send_operation second_send(owner, 1, std::span(bytes).first(1), peer);
    first_send.submit(backend);
    second_send.submit(backend);
    okay &= wait(first.state()) && wait(second.state());
    okay &= first.state()->stored_result().transferred == 2 && second.state()->stored_result().transferred == 1;
    hd::udp_receive_operation huge(owner, 2, hd::k_max_datagram_bytes + 1);
    huge.submit(backend);
    okay &= wait(huge.state()) && huge.state()->stored_result().code == hh::outcome_code::limit_exceeded;
    hd::udp_receive_operation truncated(owner, 2, 2);
    truncated.submit(backend);
    hd::udp_send_operation oversized(owner, 1, bytes, peer);
    oversized.submit(backend);
    okay &= wait(truncated.state()) && truncated.state()->stored_result().code == hh::outcome_code::limit_exceeded;
    hd::udp_receive_operation cancel(owner, 2, 3);
    cancel.submit(backend);
    okay &= backend.request_cancel(*cancel.state()) == hh::outcome_code::ok;
    okay &= wait(cancel.state()) && cancel.state()->stored_result().code == hh::outcome_code::cancelled;
    hd::read_operation wrong(owner, 2, bytes);
    wrong.submit(backend);
    okay &= wait(wrong.state()) && wrong.state()->stored_result().code == hh::outcome_code::invalid_state;
    hd::udp_receive_operation closed(owner, 2, 3);
    closed.submit(backend);
    backend.release_connection(2);
    okay &= wait(closed.state()) && closed.state()->stored_result().code == hh::outcome_code::connection_closed;
    backend.close();
    ex.run_pending();
    return okay;
}
}  // namespace io_udp_contract
#endif  // TEST_UNIT_IO_UDP_BACKEND_CONTRACT_HPP_
