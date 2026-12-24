/* Copyright (C) 2026 Sebastiano Merlino; SPDX-License-Identifier: LGPL-2.1-or-later */
#include <sys/stat.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>  // NOLINT(build/c++17): C++20 tests.
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include "./quic_tls_peer.hpp"
#include "./quic_owner_peer.hpp"
#include "test/support/http3_network_owner.hpp"
#include "./littletest.hpp"

// MinGW's <stdlib.h> does not declare POSIX setenv/unsetenv; the CRT
// _putenv("VAR=value") / _putenv("VAR=") pair sets and removes variables
// (the debug_dump_request_body fixtures' established env pattern). The
// helpers take std::string because path::c_str() widens to const wchar_t*
// on Windows while these CRT/stat calls take narrow characters. The
// interop-mode and keylog-path environment mutations all go through these.
#ifdef _WIN32
void interop_setenv(const std::string& name, const std::string& value) {
    _putenv((name + '=' + value).c_str());
}
void interop_unsetenv(const std::string& name) {
    _putenv((name + '=').c_str());
}
#else
void interop_setenv(const std::string& name, const std::string& value) {
    ::setenv(name.c_str(), value.c_str(), 1);
}
void interop_unsetenv(const std::string& name) {
    ::unsetenv(name.c_str());
}
#endif

LT_BEGIN_SUITE(interop_tls_suite)
    void set_up() {}
    void tear_down() {}
LT_END_SUITE(interop_tls_suite)
LT_BEGIN_AUTO_TEST(interop_tls_suite, exact_hq_offer_and_explicit_secret_export)
    const auto path = std::filesystem::temp_directory_path() / "task163-tls.keys";
    std::filesystem::remove(path);
    interop_setenv("SSLKEYLOGFILE", path.string());
    interop_unsetenv("LIBHTTPSERVER_INTEROP_TEST_MODE");
    hd::tls_credentials_registry registry;
    auto config = quic_test::credentials();
    config.hosts[0].alpn = {"hq-interop"};
    LT_ASSERT(registry.replace(config).ok());
    {
        // The scope retires every peer's keylog handle before the trailing
        // remove. POSIX unlinks open files; Windows refuses DeleteFile on a
        // file another handle still owns (the round-10 tls-yes sharing
        // violation), and each session's keylog fd only closes in ~impl.
        quic_test::connection disabled(registry.acquire()->select_default(), quic_test::client_context(), "a.example", {"hq-interop"});
        LT_CHECK(!disabled.connect());
        LT_CHECK(!std::filesystem::exists(path));
        interop_setenv("LIBHTTPSERVER_INTEROP_TEST_MODE", "1");
        quic_test::connection enabled(registry.acquire()->select_default(), quic_test::client_context(), "a.example", {"hq-interop"});
        LT_ASSERT(enabled.connect());
        LT_CHECK(enabled.client.alpn() == "hq-interop");
        LT_CHECK(enabled.server.negotiated_protocol() == hd::tls_negotiated_protocol::other);
        LT_CHECK(enabled.client.early_secrets == 0);
        std::ifstream keys(path);
        const std::string material{std::istreambuf_iterator<char>(keys), {}};
        LT_CHECK(material.find("SERVER_TRAFFIC_SECRET_0 ") != std::string::npos);
        LT_CHECK(material.find("CLIENT_HANDSHAKE_TRAFFIC_SECRET ") != std::string::npos);
        struct stat mode{};
        LT_ASSERT(stat(path.string().c_str(), &mode) == 0);
        // The 0600 assertion is POSIX-owned: Windows stat reports CRT/overlay
        // mode bits without the POSIX permission semantic (round-10 failure).
#ifndef _WIN32
        LT_CHECK((mode.st_mode & 0777) == 0600);
#endif
        for (const auto& offers : std::vector<std::vector<std::string>>{{}, {"h2"}, {"hq"}}) {
            quic_test::connection rejected(registry.acquire()->select_default(), quic_test::client_context(), "a.example", offers);
            LT_CHECK(!rejected.connect());
        }
    }
    interop_unsetenv("LIBHTTPSERVER_INTEROP_TEST_MODE");
    interop_unsetenv("SSLKEYLOGFILE");
    std::filesystem::remove(path);
LT_END_AUTO_TEST(exact_hq_offer_and_explicit_secret_export)
LT_BEGIN_AUTO_TEST(interop_tls_suite, partial_initial_keeps_file_pump_parked_before_negotiated_flow)
    interop_setenv("LIBHTTPSERVER_INTEROP_TEST_MODE", "1");
    hd::tls_credentials_registry registry;
    auto config = quic_test::credentials();
    config.hosts[0].alpn = {"hq-interop"};
    LT_ASSERT(registry.replace(config).ok());
    quic_test::peer client(quic_test::client_context(), "a.example", {"hq-interop"}, nullptr, false);
    LT_ASSERT(client.step());
    const std::array<std::byte, 12> cid{std::byte{1}};
    std::vector<std::byte> payload(1200), scratch(1600);
    LT_ASSERT(hd::encode_quic_frame(hd::quic_crypto_frame{0, std::span(client.output[0]).first(100)}, payload,
                                 {hd::quic_packet_kind::initial, hd::quic_endpoint_role::client}).code == hd::quic_codec_code::ok);
    hd::quic_initial_keys keys;
    LT_ASSERT(hd::derive_quic_initial_keys(cid, keys) == hd::quic_crypto_code::ok);
    hd::quic_packet_write write;
    write.destination = cid;
    write.payload = payload;
    auto packet = std::make_shared<hd::io_datagram>();
    packet->bytes.resize(1600);
    auto encoded = hd::protect_quic_packet(keys.client, write, packet->bytes, scratch);
    LT_ASSERT(encoded.code == hd::quic_crypto_code::ok);
    packet->bytes.resize(encoded.consumed);
    packet->peer.peer.address = *httpserver::net::parse_address("127.0.0.1");
    packet->peer.peer.port = 4433;
    packet->socket_id = 1;
    hd::quic_admission_limits limits;
    limits.require_retry = false;
    limits.cid_length = 12;
    hd::quic_server_admission admission(limits);
    auto pending = admission.receive(packet, 0);
    auto facts = admission.inspect(pending.pending);
    LT_ASSERT(facts);
    httpserver::manual_executor executor;
    httpserver::server::route_registry routes;
    httpserver::server::peer_policy policy;
    const auto root = std::filesystem::canonical(std::filesystem::temp_directory_path());
    h3net::connection owner(registry.acquire()->select_default(), *facts, routes, executor, 1, policy, root.string());
    owner.on_datagram(packet);
    owner.tick(h3net::clock_type::now());
    LT_CHECK(owner.failure().empty());
    LT_CHECK(!owner.connected());
    interop_unsetenv("LIBHTTPSERVER_INTEROP_TEST_MODE");
LT_END_AUTO_TEST(partial_initial_keeps_file_pump_parked_before_negotiated_flow)
LT_BEGIN_AUTO_TEST(interop_tls_suite, secret_export_rejects_symlinks_and_fails_closed_at_size_bound)
    const auto root = std::filesystem::temp_directory_path() / "task163-keylog-bound";
    std::filesystem::remove_all(root);
    std::filesystem::create_directory(root);
    const auto destination = root / "destination", path = root / "keys";
    std::ofstream(destination).write("original", 8);
    // Unprivileged Windows cannot create symbolic links (no
    // SeCreateSymbolicLinkPrivilege/Developer Mode); the fixture creation is
    // environmental, and the keylog-symlink refusal evidence is POSIX-owned.
    std::error_code symlink_ec;
    std::filesystem::create_symlink(destination, path, symlink_ec);
    LT_SKIP_IF(static_cast<bool>(symlink_ec),
               "symlink fixtures need symlink privileges; refusal evidence is POSIX-owned");
    interop_setenv("LIBHTTPSERVER_INTEROP_TEST_MODE", "1");
    interop_setenv("SSLKEYLOGFILE", path.string());
    hd::tls_credentials_registry registry;
    auto config = quic_test::credentials();
    config.hosts[0].alpn = {"hq-interop"};
    LT_ASSERT(registry.replace(config).ok());
    bool rejected = false;
    try {
        quic_test::connection peer(registry.acquire()->select_default(), quic_test::client_context(), "a.example", {"hq-interop"});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    LT_CHECK(rejected);
    LT_CHECK(std::filesystem::file_size(destination) == 8);
    std::filesystem::remove(path);
    std::ofstream(path).write(std::string(1048576, 'x').data(), 1048576);
    quic_test::connection full(registry.acquire()->select_default(), quic_test::client_context(), "a.example", {"hq-interop"});
    LT_CHECK(!full.connect());
    LT_CHECK(std::filesystem::file_size(path) == 1048576);
    interop_unsetenv("LIBHTTPSERVER_INTEROP_TEST_MODE");
    interop_unsetenv("SSLKEYLOGFILE");
    std::filesystem::remove_all(root);
LT_END_AUTO_TEST(secret_export_rejects_symlinks_and_fails_closed_at_size_bound)
LT_BEGIN_AUTO_TEST(interop_tls_suite, hq_empty_peer_cid_rebinding_after_server_cid_rotation)
    interop_setenv("LIBHTTPSERVER_INTEROP_TEST_MODE", "1");
    const auto root = std::filesystem::temp_directory_path() / "task173-hq-cid-rebind";
    std::filesystem::create_directories(root);
    const std::string content(65536, 'x');
    std::ofstream(root / "file").write(content.data(), content.size());
    owner_test::peer f(65527, nullptr, nullptr, root.string(), true);
    f.connect();
    f.drain(20);
    LT_ASSERT(f.issued.contains(1));
    LT_ASSERT_EQ(f.issued[1].size(), f.server_cid.size());
    std::copy(f.issued[1].begin(), f.issued[1].end(), f.server_cid.begin());
    const std::array<hd::quic_frame, 1> ping{hd::quic_ping_frame{}};
    f.send(ping, f.address);
    f.drain(10);
    const std::string request = "GET /file\r\n";
    const std::array<hd::quic_frame, 1> get{hd::quic_stream_frame{0, 0, std::as_bytes(std::span(request)), true}};
    for (auto stream : {0u, 4u, 8u}) {
        auto requests = get;
        std::get<hd::quic_stream_frame>(requests[0]).stream = stream;
        f.send(requests, f.address);
    }
    unsigned old_packets = 0;
    for (unsigned turn = 0; turn < 100; ++turn) {
        auto sent = f.prepare();
        if (!sent) continue;
        f.server->emitted(true, f.now);
        ++old_packets;  // Deliberately strand the old-path flight without ACKs.
    }
    LT_CHECK(old_packets >= 2);
    auto candidate = f.address;
    candidate.peer.port = 5000;
    f.send(ping, candidate);
    bool saw_challenge = false;
    for (unsigned turn = 0; turn < 20; ++turn) {
        auto sent = f.prepare();
        if (!sent) continue;
        f.server->emitted(true, f.now);
        if (sent->peer != candidate) continue;  // The old NAT mapping is gone.
        std::array<std::byte, 1600> plain{};
        unsigned level = 0;
        std::uint64_t number = 0;
        auto frames = f.decode(*sent, plain, level, number);
        for (const auto& frame : frames) if (const auto* challenge = std::get_if<hd::quic_path_frame>(&frame); challenge && !challenge->response) {
            saw_challenge = true;
            const std::array<hd::quic_frame, 2> response{hd::quic_path_frame{true, challenge->data}, hd::quic_padding_frame{1100}};
            f.send(response, candidate);
        }
        if (saw_challenge && sent->bytes.size() == 1200) break;
    }
    LT_CHECK(saw_challenge);
    f.address = candidate;
    for (unsigned turn = 0; turn < 1000 && !(f.fins[0] && f.fins[4] && f.fins[8]); ++turn) if (auto sent = f.prepare()) {
        f.server->emitted(true, f.now);
        const auto before = f.output[0].size();
        f.accept(*sent);
        if (f.output[0].size() > before) LT_CHECK(sent->peer == candidate);
    }
    const auto expected = std::as_bytes(std::span(content));
    for (auto stream : {0u, 4u, 8u}) {
        LT_CHECK(f.output[stream] == std::vector<std::byte>(expected.begin(), expected.end()));
        LT_CHECK(f.fins[stream]);
    }
    LT_CHECK(f.server->failure().empty());
    std::filesystem::remove_all(root);
    interop_unsetenv("LIBHTTPSERVER_INTEROP_TEST_MODE");
LT_END_AUTO_TEST(hq_empty_peer_cid_rebinding_after_server_cid_rotation)
LT_BEGIN_AUTO_TEST(interop_tls_suite, peer_key_update_appends_updated_traffic_secrets_to_the_keylog)
    const auto path = std::filesystem::temp_directory_path() / "task173-update.keys";
    std::filesystem::remove(path);
    interop_setenv("LIBHTTPSERVER_INTEROP_TEST_MODE", "1");
    interop_setenv("SSLKEYLOGFILE", path.string());
    {
        owner_test::peer f;
        f.connect();
        const auto keylog_lines = [&path]() {
            std::ifstream keys(path);
            std::vector<std::string> lines;
            for (std::string line; std::getline(keys, line);) lines.push_back(line);
            return lines;
        };
        const auto secrets_for = [](const std::vector<std::string>& lines, const char* label) {
            std::vector<std::string> found;
            const std::string head(label);
            for (const auto& line : lines)
                if (line.compare(0, head.size(), head) == 0) found.push_back(line.substr(head.size() + 1));
            return found;
        };
        const auto before = keylog_lines();
        const auto server_before = secrets_for(before, "SERVER_TRAFFIC_SECRET_0");
        const auto client_before = secrets_for(before, "CLIENT_TRAFFIC_SECRET_0");
        LT_ASSERT(!server_before.empty());
        LT_ASSERT(!client_before.empty());
        // The client flips its key phase, so the next packet carries the
        // flipped bit and the server must promote its read keys and answer
        // with its own update — the moment the appended records cover.
        LT_CHECK(f.keys.prepare_next_application_keys(hd::quic_key_direction::write) == hd::quic_crypto_code::ok);
        LT_CHECK(f.keys.advance_write_keys(true, true) == hd::quic_crypto_code::ok);
        const std::array<hd::quic_frame, 1> ping{hd::quic_ping_frame{}};
        f.send(ping, f.address);
        f.drain(20);
        LT_CHECK(f.server->failure().empty());
        const auto after = keylog_lines();
        const auto server_after = secrets_for(after, "SERVER_TRAFFIC_SECRET_0");
        const auto client_after = secrets_for(after, "CLIENT_TRAFFIC_SECRET_0");
        LT_ASSERT_EQ(server_after.size(), server_before.size() + 1);
        LT_ASSERT_EQ(client_after.size(), client_before.size() + 1);
        // The server's read direction runs on the client's write secret, so
        // the appended CLIENT record is exactly the client's phase-1 secret.
        const auto* flipped = f.keys.keys(hd::quic_key_level::application, hd::quic_key_direction::write);
        LT_ASSERT(flipped != nullptr);
        std::string expected;
        if (flipped) {
            constexpr char digits[] = "0123456789abcdef";
            for (const auto byte : flipped->secret.bytes()) {
                const auto value = static_cast<unsigned char>(byte);
                expected.push_back(digits[value >> 4]);
                expected.push_back(digits[value & 0x0F]);
            }
        }
        LT_CHECK(client_after.back().substr(65) == expected);
        // Both appended records reuse the handshake's client random as the
        // identifier and carry the suite's hash-width secret; the server
        // record's secret is new relative to the handshake's.
        LT_CHECK(client_after.back().size() == 65 + expected.size());
        LT_CHECK(server_after.back().size() == 65 + expected.size());
        LT_CHECK(client_after.back().compare(0, 64, client_before.front(), 0, 64) == 0);
        LT_CHECK(server_after.back().compare(0, 64, client_before.front(), 0, 64) == 0);
        LT_CHECK(server_after.back().substr(65) != server_before.front().substr(65));
    }
    interop_unsetenv("LIBHTTPSERVER_INTEROP_TEST_MODE");
    interop_unsetenv("SSLKEYLOGFILE");
    std::filesystem::remove(path);
LT_END_AUTO_TEST(peer_key_update_appends_updated_traffic_secrets_to_the_keylog)
LT_BEGIN_AUTO_TEST_ENV()
    AUTORUN_TESTS()
LT_END_AUTO_TEST_ENV()
