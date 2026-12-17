/*
     This file is part of libhttpserver
     Copyright (C) 2011-2026 Sebastiano Merlino
     SPDX-License-Identifier: LGPL-2.1-or-later
*/
#if defined(_WIN32)
#include <ws2tcpip.h>  // socklen_t and the INADDR_LOOPBACK spelling.
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#endif
#include <unistd.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cerrno>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <utility>
#include <cstdint>
#include <httpserver/concurrency/resume_signal.hpp>
#include <httpserver/detail/tls_session.hpp>
#include <httpserver/detail/io_poll_sys.hpp>
#include <httpserver/exchange.hpp>
#include "../unit/http2_request_fixture.hpp"
#include "../unit/tls_credentials_fixture.hpp"
#include <parity/behavior_profiles.hpp>
namespace {
namespace h = httpserver;
namespace hd = h::detail;
using clock_type = std::chrono::steady_clock;
struct counters {
    unsigned started = 0, completed = 0, cancelled = 0;
    std::size_t uploaded = 0, data = 0;
};
struct lifetime {
    counters& counts;
    h::stop_token token;
    ~lifetime() { if (token.stop_requested()) ++counts.cancelled; }
};
struct connection {
    hd::pollsys::native_socket_t fd;
    counters& counts;
    h::resume_signal& hold;
    h::resume_signal& upload;
    h::server::resource_budget budget = h2test::budget();
    h::server::route_registry routes;
    h::manual_executor executor;
    hd::tls_session tls;
    std::vector<std::unique_ptr<h::websocket::session>> sessions;
    std::unique_ptr<parity::behavior_profile> behavior;
    std::unique_ptr<hd::http2_request_engine> engine;
    std::vector<std::byte> ciphertext;
    std::vector<std::uint8_t> inspect;
    std::size_t sent = 0, total = 0, magic = 24;
    bool connected = false, terminal = false;
    clock_type::time_point deadline = clock_type::now() + std::chrono::seconds(15);
    connection(hd::pollsys::native_socket_t socket, hd::tls_credentials_selection selection, counters& c, h::resume_signal& a, h::resume_signal& b,
               const std::string& profile, h::server::resource_budget enclosing, bool probe)
        : fd(socket), counts(c), hold(a), upload(b), tls(std::move(selection), true) {
        if (probe) deadline = clock_type::now() + std::chrono::seconds(60);
        if (enclosing.valid()) {
            h::server::budget_limits limits;
            for (unsigned i = 0; i < h::server::resource_count; ++i) {
                auto kind = static_cast<h::server::resource>(i);
                limits.set(kind, enclosing.capacity(kind));
            }
            limits.set(h::server::resource::connections, 1);
            if (!enclosing.child(limits, budget).ok()) throw std::runtime_error("child budget refused");
        }
        if (!h::server::route_registry::create(budget, routes).ok()) throw std::runtime_error("routes refused");
        for (auto method : {h::http::method_id::get, h::http::method_id::post}) {
            routes.route(h::http::method::known(method), "/", [](h::exchange& x) -> h::task<void> {
                x.admit_body({1048576}); auto body = co_await x.body().collect(1048576);
                if (!body.status.ok()) co_return;
                x.start_response(h::http::status::from_code(200), {});
                const std::string bytes = "http2 fixture";
                co_await x.writer().write(std::as_bytes(std::span(bytes))); co_await x.writer().finish();
            });
        }
        routes.route(h::http::method::known(h::http::method_id::get), "/health", [](h::exchange& x) -> h::task<void> {
            x.respond(h::http::status::from_code(204), {}); co_return;
        });
        routes.route(h::http::method::known(h::http::method_id::get), "/hold", [this](h::exchange& x) -> h::task<void> {
            ++counts.started; lifetime guard{counts, x.cancellation()}; co_await hold.wait();
            x.respond(h::http::status::from_code(200), {}); ++counts.completed;
        });
        routes.route(h::http::method::known(h::http::method_id::post), "/upload-hold", [this](h::exchange& x) -> h::task<void> {
            ++counts.started; lifetime guard{counts, x.cancellation()};
            x.admit_body({1048576}); co_await upload.wait();
            std::array<std::byte, 4096> buffer{};
            for (;;) {
                auto read = co_await x.body().read_some(buffer);
                if (!read.status.ok()) co_return;
                counts.uploaded += read.data.size();
                if (read.end_of_body) break;
            }
            x.respond(h::http::status::from_code(200), {}); ++counts.completed;
        });
        routes.route(h::http::method::known(h::http::method_id::get), "/large", [](h::exchange& x) -> h::task<void> {
            x.start_response(h::http::status::from_code(200), {});
            const std::string bytes(16384, 'L');
            for (unsigned i = 0; i < 8; ++i) co_await x.writer().write(std::as_bytes(std::span(bytes)));
            co_await x.writer().finish();
        });
        routes.route(h::http::method::known(h::http::method_id::connect), "/ws", [this](h::exchange& x) -> h::task<void> {
            auto upgraded = co_await x.upgrade({});
            if (!upgraded.status.ok()) {
                x.respond(upgraded.rejection_status, {}); co_return;
            }
            if (sessions.size() >= 16) throw std::runtime_error("WS fixture limit");
            auto retained = std::make_unique<h::websocket::session>(std::move(*upgraded.session));
            auto& session = *retained;
            sessions.push_back(std::move(retained));
            for (;;) {
                auto received = co_await session.receive();
                if (!received.status.ok()) co_return;
                if (!received.value) co_return;
                auto& message = *received.value;
                auto sent = session.try_send(message.kind, message.data);
                if (sent.disposition != h::websocket::send_disposition::accepted) throw std::runtime_error("WS echo refused");
            }
        });
        hd::http2_request_limits limits;
        limits.max_streams = 16;
        hd::request_dispatch_context dispatch;
        if (!profile.empty()) {
            behavior = std::make_unique<parity::behavior_profile>(budget);
            behavior->install(profile, PARITY_DATA_ROOT);
            routes = std::move(behavior->routes);
            dispatch = behavior->context();
        }
        sockaddr_storage address{};
        socklen_t size = sizeof(address);
        if (getpeername(fd, reinterpret_cast<sockaddr*>(&address), &size)) throw std::runtime_error("transport peer snapshot");
        h::net::peer_address peer;
        hd::pollsys::fill_peer(address, peer);
        engine = std::make_unique<hd::http2_request_engine>(budget, routes, executor, limits, dispatch, 1, peer);
    }
    ~connection() { engine.reset(); executor.run_pending(); hd::pollsys::close_socket(fd); }
    void observe(std::span<const std::uint8_t> bytes) {
        auto skip = std::min(magic, bytes.size()); magic -= skip; bytes = bytes.subspan(skip);
        inspect.insert(inspect.end(), bytes.begin(), bytes.end());
        while (inspect.size() >= 9) {
            auto n = (std::size_t{inspect[0]} << 16) | (std::size_t{inspect[1]} << 8) | inspect[2];
            if (n > 65536) {
                inspect.clear(); return;
            }
            if (inspect.size() < n + 9) break;
            if (inspect[3] == 0) counts.data += n;
            inspect.erase(inspect.begin(), inspect.begin() + n + 9);
        }
    }
    bool step(std::int16_t events) {
        if (clock_type::now() > deadline || total > 8 * 1024 * 1024) return false;
        std::array<std::byte, 16384> buffer{};
        if (events & hd::pollsys::k_readable) {
            const auto got = hd::pollsys::read_some(fd, buffer.data(),
                std::min(buffer.size(), tls.input_capacity()));
            if (got.status == hd::pollsys::sys_status::closed_reset) return false;
            if (got.status == hd::pollsys::sys_status::ok) {
                total += got.transferred;
                if (!tls.feed(std::span(buffer).first(got.transferred))) return false;
            } else if (got.status != hd::pollsys::sys_status::would_block) {
                return false;
            }
        }
        for (unsigned pump = 0; pump < 64; ++pump) {
            if (!connected) {
                auto result = tls.handshake();
                if (result.state == hd::tls_session::progress::complete) {
                    if (tls.negotiated_protocol() != hd::tls_negotiated_protocol::h2) throw std::runtime_error("ALPN h2 required");
                    connected = true;
                } else if (result.state == hd::tls_session::progress::failed) {
                    return false;
                }
            }
            bool progress = false;
            if (connected && !terminal) {
                auto read = tls.read(buffer);
                if (read.state == hd::tls_session::progress::complete && read.bytes) {
                    auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(buffer.data()), read.bytes);
                    observe(bytes); h2test::feed(*engine, bytes, clock_type::now()); progress = true;
                    executor.run_pending();
                } else if (read.state == hd::tls_session::progress::eof || read.state == hd::tls_session::progress::failed) {
                    return false;
                }
                engine->begin_turn(); executor.run_pending();
                auto out = engine->output(clock_type::now());
                if (!out.empty()) {
                    auto result = tls.write({reinterpret_cast<const std::byte*>(out.data()), out.size()});
                    if (result.bytes) {
                        engine->advance_output(result.bytes); progress = true;
                    }
                    if (result.state == hd::tls_session::progress::failed) return false;
                }
                if (engine->failure() && engine->output().empty()) terminal = true;
            }
            if (connected && terminal) {
                // Retire GOAWAY and TLS close_notify before dropping TCP. A
                // peer may already have sent the rejected frame's remaining
                // payload; consuming it avoids an abortive unread-data close.
                auto read = tls.read(buffer);
                if (read.state == hd::tls_session::progress::eof) return false;
                if (read.bytes) progress = true;
                tls.shutdown();
            }
            if (sent == ciphertext.size()) {
                ciphertext.clear(); sent = 0;
                auto n = tls.drain(buffer);
                if (n) {
                    ciphertext.assign(buffer.begin(), buffer.begin() + n); progress = true;
                }
            }
            if (sent < ciphertext.size()) {
                const auto put = hd::pollsys::write_some(fd, ciphertext.data() + sent,
                                                         ciphertext.size() - sent);
                if (put.status == hd::pollsys::sys_status::ok) {
                    sent += put.transferred; total += put.transferred; progress = true;
                } else if (put.status != hd::pollsys::sys_status::would_block) {
                    return false;
                }
            }
            if (!progress) break;
        }
        return true;
    }
};
}  // namespace
int main(int argc, char** argv) {
    try {
#if !defined(_WIN32)
        signal(SIGPIPE, SIG_IGN);
#endif
#if defined(_WIN32)
        // Pinned for the process lifetime like the wake-source and listener
        // references (io_poll_sys.hpp refcount note); process exit reclaims it.
        if (!hd::pollsys::ensure_winsock()) throw std::runtime_error("winsock startup");
#endif
        const bool probe = argc == 2 && std::string_view(argv[1]) == "--resource-probe";
        std::string profile;
        if (argc == 3 && std::string_view(argv[1]) == "--behavior-profile") profile = argv[2];
        else if (argc != 1 && !probe) throw std::runtime_error("usage: http2_tls_fixture [--behavior-profile profile]");
        hd::tls_credentials_registry registry;
        if (!registry.replace(tls_test::credentials()).ok()) throw std::runtime_error("TLS credentials");
        hd::pollsys::native_socket_t listener = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener == hd::pollsys::k_invalid_socket || bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 64)) throw std::runtime_error("loopback listen");
        socklen_t length = sizeof(address); getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
#if defined(_WIN32)
        hd::pollsys::set_nonblocking(listener, true);
#else
        fcntl(listener, F_SETFL, O_NONBLOCK); fcntl(STDIN_FILENO, F_SETFL, O_NONBLOCK);
#endif
        std::cout << "READY " << ntohs(address.sin_port) << std::endl;
        auto enclosing = h2test::budget();
        counters counts; h::resume_signal hold, upload;
        std::vector<std::unique_ptr<connection>> peers;
        std::string commands; unsigned accepted = 0;
        const auto deadline = clock_type::now() + std::chrono::minutes(15);
        bool running = true;
        while (running && clock_type::now() < deadline && accepted < 1024) {
            std::vector<hd::pollsys::poll_slot> polls{{listener, hd::pollsys::k_readable, 0}};
#if !defined(_WIN32)
            // The stdin command channel is driven only by the POSIX parity
            // lanes; on Windows the fixture builds but never serves commands.
            polls.push_back({STDIN_FILENO, hd::pollsys::k_readable, 0});
#endif
            for (auto& peer : peers)
                polls.push_back({peer->fd, static_cast<hd::pollsys::event_mask>(hd::pollsys::k_readable
                                     | (peer->sent < peer->ciphertext.size() ? hd::pollsys::k_writable : 0)), 0});
            const std::size_t peer_base = polls.size() - peers.size();
            if (hd::pollsys::poll_call(polls.data(), polls.size(), 20) < 0) {
#if defined(_WIN32)
                if (::WSAGetLastError() != WSAEINTR) throw std::runtime_error("poll");
#else
                if (errno != EINTR) throw std::runtime_error("poll");
#endif
            }
#if !defined(_WIN32)
            if (polls[1].revents & hd::pollsys::k_readable) {
                char input[1024]; auto n = read(STDIN_FILENO, input, sizeof(input));
                if (n <= 0) running = false;
                else commands.append(input, n);
                while (commands.find('\n') != std::string::npos) {
                    auto end = commands.find('\n'); auto command = commands.substr(0, end); commands.erase(0, end + 1);
                    if (command == "STOP") {
                        running = false;
                    } else if (command == "RELEASE") {
                        hold.signal();
                    } else if (command == "UPLOAD") {
                        upload.signal();
                    } else if (command == "STATS") {
                        std::cout << "STATS " << counts.started << ' ' << counts.completed << ' ' << counts.cancelled
                                  << ' ' << counts.uploaded << ' ' << counts.data << std::endl;
                    } else if (command == "BUDGETS") {
                        std::cout << '{';
                        for (auto kind : {h::server::resource::connections, h::server::resource::streams, h::server::resource::header_bytes,
                                          h::server::resource::body_buffer_bytes, h::server::resource::response_queue_bytes}) {
                            if (kind != h::server::resource::connections) std::cout << ',';
                            std::cout << '\"' << h::server::to_string(kind) << "\":" << enclosing.in_use(kind);
                        }
                        std::cout << '}' << std::endl;
                    } else {
                        throw std::runtime_error("unknown fixture command");
                    }
                }
                if (commands.size() > 4096) throw std::runtime_error("command limit");
            }
            if (polls[1].revents & hd::pollsys::k_poll_hangup) running = false;
#endif
            for (std::size_t i = peers.size(); i > 0; --i) {
                if (!peers[i - 1]->step(polls[peer_base + i - 1].revents)) peers.erase(peers.begin() + i - 1);
            }
            if ((polls[0].revents & hd::pollsys::k_readable) && peers.size() < 16) {
                hd::pollsys::native_socket_t fd = hd::pollsys::k_invalid_socket;
                if (hd::pollsys::accept_one(listener, &fd).status == hd::pollsys::sys_status::ok) {
                    ++accepted;
                    peers.push_back(std::make_unique<connection>(fd, registry.acquire()->select_default(), counts, hold, upload, profile, enclosing, probe));
                }
            }
        }
        peers.clear(); hd::pollsys::close_socket(listener);
        if (running) throw std::runtime_error("fixture bound exhausted");
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
