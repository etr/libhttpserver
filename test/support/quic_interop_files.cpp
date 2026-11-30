/* Copyright (C) 2026 Sebastiano Merlino; SPDX-License-Identifier: LGPL-2.1-or-later */
#include "test/support/quic_interop_files.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>  // _open/_read/_lseeki64 (no openat/pread in MSYS2).
#include <windows.h>  // GetFileAttributes: the O_NOFOLLOW reparse check.
#endif
#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <stdexcept>
namespace hqnet {
struct files::request {
    std::string line;
    int fd = -1;
    std::uint64_t offset = 0, size = 0;
    std::array<hd::quic_information_id, 8> pending{};
    bool finished = false;
    ~request() { if (fd >= 0) ::close(fd); }
};
#if defined(_WIN32)
files::files(const std::string& root) : root_path_(root) {
    // No directory descriptors on Windows: the root stays a validated
    // path instead of the POSIX O_DIRECTORY directory fd. The REPARSE_
    // POINT check refuses a symlinked/junctioned root just like POSIX
    // O_NOFOLLOW refuses to follow one.
    const DWORD attributes = ::GetFileAttributesA(root_path_.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
            || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        throw std::runtime_error("interop root unavailable");
    }
}
#else
files::files(const std::string& root) : root_(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
    if (root_ < 0) throw std::runtime_error("interop root unavailable");
}
#endif
files::~files() { if (root_ >= 0) ::close(root_); }
void files::receive(hd::quic_stream_state& stream, hd::quic_flow_control& flow) {
    auto& owned = requests_[stream.id()];
    if (!owned) owned = std::make_unique<request>();
    auto& r = *owned;
    std::array<std::byte, 1024> input{};
    for (;;) {
        auto read = stream.read(input);
        if (read.code != hd::quic_stream_code::ok) throw std::runtime_error("interop read failed");
        if (!read.bytes) break;
        if (r.fd >= 0 || r.finished || r.line.size() + read.bytes > 4096) throw std::runtime_error("interop request bound");
        r.line.append(reinterpret_cast<const char*>(input.data()), read.bytes);
        if (!flow.consume_protocol(stream, stream.consumed())) throw std::runtime_error("interop consumption failed");
    }
    if (r.fd >= 0 || r.finished) return;
    auto end = r.line.find("\r\n");
    if (end == std::string::npos) {
        if (stream.final_size() && stream.consumed() == *stream.final_size()) throw std::runtime_error("incomplete interop request");
        return;
    }
    if (end + 2 != r.line.size() || !r.line.starts_with("GET /")) throw std::runtime_error("malformed interop GET");
    const auto name = r.line.substr(5, end - 5);
    if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\\0", 0, 3) != std::string::npos) throw std::runtime_error("unsafe interop path");
#if defined(_WIN32)
    // The O_NOFOLLOW analog: refuse reparse points instead of following
    // them (best-effort, not atomic like POSIX O_NOFOLLOW; the name was
    // already validated against separators and dot entries above).
    const std::string full = root_path_ + '/' + name;
    const DWORD attributes = ::GetFileAttributesA(full.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw std::runtime_error("interop file unavailable");
    }
    const auto fd = ::_open(full.c_str(), _O_RDONLY | _O_BINARY | _O_NOINHERIT);
#else
    const auto fd = ::openat(root_, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
#endif
    struct stat info{};
    if (fd < 0) throw std::runtime_error("interop file unavailable");
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 || info.st_size > 16 * 1024 * 1024) {
        ::close(fd);
        throw std::runtime_error("interop regular file bound");
    }
    r.fd = fd;
    r.size = info.st_size;
    r.line.clear();
}
void files::pump(hd::quic_flow_control& flow, hd::quic_recovery& recovery) {
    for (auto& [id, owned] : requests_) {
        auto& r = *owned;
        if (r.fd < 0 || r.finished) continue;
        auto slot = std::find(r.pending.begin(), r.pending.end(), 0);
        if (slot == r.pending.end()) continue;
        const auto requested = std::min<std::uint64_t>(8192, r.size - r.offset);
        auto allowance = flow.send_allowance(id, r.offset, requested);
        if (!allowance) continue;
        std::array<std::byte, 8192> bytes{};
        const auto count = allowance.bytes;
#if defined(_WIN32)
        // pread(2) emulation: the fixture pumps requests sequentially on
        // one thread, so the lseek-restore dance cannot interleave with
        // another reader of the same descriptor.
        const __int64 restored = ::_lseeki64(r.fd, 0, SEEK_CUR);
        if (::_lseeki64(r.fd, static_cast<__int64>(r.offset), SEEK_SET) < 0) {
            throw std::runtime_error("interop file changed or read failed");
        }
        const int seen = count ? ::_read(r.fd, bytes.data(), static_cast<unsigned>(count)) : 0;
        ::_lseeki64(r.fd, restored, SEEK_SET);
        if (seen < 0 || static_cast<std::uint64_t>(seen) != count) {
            throw std::runtime_error("interop file changed or read failed");
        }
#else
        if (count && pread(r.fd, bytes.data(), count, r.offset) != static_cast<ssize_t>(count)) throw std::runtime_error("interop file changed or read failed");
#endif
        const bool fin = r.offset + count == r.size;
        auto retained = recovery.retain_stream({id, r.offset, std::span(bytes).first(count), fin});
        if (!retained) {
            if (retained.code == hd::quic_recovery_code::capacity || retained.code == hd::quic_recovery_code::no_memory) continue;
            throw std::runtime_error("interop STREAM retention failed");
        }
        *slot = retained.id;
        r.offset += count;
        r.finished = fin;
    }
}
void files::completed(const hd::quic_information_completion& receipt) {
    const auto found = requests_.find(receipt.stream);
    if (receipt.kind != hd::quic_information_kind::stream || found == requests_.end()) return;
    auto& r = *found->second;
    auto slot = std::find(r.pending.begin(), r.pending.end(), receipt.id);
    if (!receipt.id || slot == r.pending.end()) throw std::runtime_error("interop completion identity");
    *slot = 0;
    if (receipt.fin) {
        ::close(r.fd);
        r.fd = -1;
    }
}
void files::cancel(std::uint64_t stream, hd::quic_recovery& recovery) {
    if (auto found = requests_.find(stream); found != requests_.end()) {
        for (auto id : found->second->pending) if (id) recovery.cancel_information(id);
        requests_.erase(found);
    }
}
std::size_t files::active_files() const {
    return std::count_if(requests_.begin(), requests_.end(), [](const auto& entry) { return entry.second->fd >= 0; });
}
}  // namespace hqnet
