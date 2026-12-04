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
     License along with this library; if not, write to the file
     LICENSE in the distribution; if not, write to the Free Software
     Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
     02110-1301 USA
*/

#ifndef TEST_UNIT_RESPONSE_SOURCE_RIG_HPP_
#define TEST_UNIT_RESPONSE_SOURCE_RIG_HPP_

// TASK-113 test rig for file, pipe and borrowed-buffer response
// sources: the temp_file scratch asset (extracted from
// response_definition_test.cpp when the file-backed suites grew), a
// destruction-counting lease keeper, a counting close operation for
// transferred std::FILE* handles, and a pre-filled pipe fixture
// (pipe(2) + fdopen, write end closed so the read end sees EOF right
// after the payload).

#include <unistd.h>
#include <fcntl.h>  // ::open(O_WRONLY|O_TRUNC); the _O_* CRT names on Windows.
#if defined(_WIN32)
#include <io.h>  // _pipe/_open/_write/_close/_fdopen (no POSIX ::pipe in MSYS2).
#endif

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>  // NOLINT(build/c++17): native v3 requires C++20.
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include <httpserver/response_sources.hpp>

namespace httpserver_test {

// reason: MSYS2/mingw does not expose POSIX ::pipe(); the Windows CRT
// equivalents from <io.h>/<fcntl.h> keep the same fd-pair shape in
// binary mode (the restoration plan recorded in
// test/PORTABILITY.md), so the parity /pipe route keeps its coverage
// on every platform. The same shims serve the checked rewrite of the
// scratch asset.
#if defined(_WIN32)
inline int rig_pipe(int* fds, std::size_t payload) noexcept {
    // The buffer must cover the whole payload: the constructor writes it
    // all before any reader exists, and a _pipe(3) write beyond the
    // buffer would block forever.
    const unsigned int bytes = payload < 4096u
        ? 4096u : static_cast<unsigned int>(payload) + 1u;
    return ::_pipe(fds, bytes, _O_BINARY);
}
inline ssize_t rig_write(int fd, const char* buffer, std::size_t size) noexcept {
    return ::_write(fd, buffer, static_cast<unsigned>(size));
}
inline int rig_close(int fd) noexcept { return ::_close(fd); }
inline std::FILE* rig_fdopen(int fd) noexcept { return ::_fdopen(fd, "rb"); }
#else
inline int rig_pipe(int* fds, std::size_t) noexcept { return ::pipe(fds); }
inline ssize_t rig_write(int fd, const char* buffer, std::size_t size) noexcept {
    return ::write(fd, buffer, size);
}
inline int rig_close(int fd) noexcept { return ::close(fd); }
inline std::FILE* rig_fdopen(int fd) noexcept { return ::fdopen(fd, "rb"); }
#endif

// RAII scratch file: created from `content`, rewritable, removed on
// destruction.
class temp_file {
 public:
    explicit temp_file(const std::string& content) {
        std::string pattern = (std::filesystem::temp_directory_path() /
                               "libhttpserver_task113_XXXXXX").string();
        const int fd = ::mkstemp(pattern.data());
        if (fd < 0) {
            throw std::system_error(errno, std::generic_category(),
                                    "task113: mkstemp " + pattern);
        }
        ::close(fd);
        path_ = std::move(pattern);
        rewrite(content);
    }

    ~temp_file() { ::unlink(path_.c_str()); }

    temp_file(const temp_file&) = delete;
    temp_file& operator=(const temp_file&) = delete;

    const std::string& path() const noexcept { return path_; }

    // Checked direct syscalls, verified by the visible size: an ofstream
    // whose open fails stays silently bad, leaving the asset untouched --
    // the truncated mid-send suites would then legally succeed on the
    // original content and the scenario would be lost (FreeBSD
    // 2026-10-30/2026-11-30/2026-12-01, full-stream timings). A platform
    // that cannot truncate fails here, with evidence, instead.
    void rewrite(const std::string& content) {
#if defined(_WIN32)
        const int fd = ::_open(path_.c_str(),
                               _O_WRONLY | _O_TRUNC | _O_BINARY | _O_NOINHERIT);
#else
        const int fd = ::open(path_.c_str(), O_WRONLY | O_TRUNC);
#endif
        if (fd < 0) {
            throw std::system_error(errno, std::generic_category(),
                                    "task113: rewrite open " + path_);
        }
        std::size_t written = 0;
        while (written < content.size()) {
            const auto n = rig_write(fd, content.data() + written,
                                     content.size() - written);
            if (n <= 0) {
                const int saved = errno;
                rig_close(fd);
                throw std::system_error(saved, std::generic_category(),
                                        "task113: rewrite write " + path_);
            }
            written += static_cast<std::size_t>(n);
        }
        if (rig_close(fd) != 0) {
            throw std::system_error(errno, std::generic_category(),
                                    "task113: rewrite close " + path_);
        }
        const std::uint64_t visible =
            static_cast<std::uint64_t>(std::filesystem::file_size(path_));
        if (visible != content.size()) {
            throw std::runtime_error("task113: rewrite left " + path_ + " at " +
                                     std::to_string(visible) + " bytes instead of " +
                                     std::to_string(content.size()));
        }
    }

 private:
    std::string path_;
};

// A lease keeper whose destructor bumps a counter held by the test:
// the borrowed-body suites pin that the frozen body block releases
// its keeper exactly once, however many definitions share it.
class tracked_keeper {
 public:
    explicit tracked_keeper(std::shared_ptr<std::atomic<int>> count)
        : count_(std::move(count)) {
    }

    ~tracked_keeper() {
        if (count_) count_->fetch_add(1, std::memory_order_relaxed);
    }

    tracked_keeper(const tracked_keeper&) = delete;
    tracked_keeper& operator=(const tracked_keeper&) = delete;

 private:
    std::shared_ptr<std::atomic<int>> count_;
};

// A body span over plain string memory (the suites build payloads as
// text).
inline std::span<const std::byte> byte_span(const std::string& text) {
    return std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(text.data()), text.size());
}

// Opens the scratch asset for reading as a std::FILE*, ready for an
// owned transfer (closing becomes the definition's business).
inline std::FILE* open_for_read(const temp_file& asset) {
    std::FILE* f = std::fopen(asset.path().c_str(), "rb");
    if (f == nullptr) {
        throw std::runtime_error("task113: fopen failed");
    }
    return f;
}

// A close operation that counts its calls: the exactly-once close
// contract of owned transfers is pinned by watching the counter, not
// by observing descriptor state.
inline httpserver::owned_close_fn counting_close(
    std::shared_ptr<std::atomic<int>> calls) {
    return [calls](std::FILE* handle) {
        calls->fetch_add(1, std::memory_order_relaxed);
        std::fclose(handle);
    };
}

// A pre-filled pipe read end as a std::FILE* (pipe(2) + fdopen; the
// write end closes immediately so the read end sees EOF right after
// the payload). One-shot by construction: no seek position, no second
// read of the same bytes.
//
// The constructor writes the entire payload through a blocking fd
// before any reader exists, so on POSIX the payload must fit the
// kernel pipe capacity: keep it at or under 4 KiB (FreeBSD's default
// capacity is 8 KiB; an 8192-byte payload blocked there forever twice).
// The Windows branch sizes its own buffer to the payload and lifts
// that bound.
class filled_pipe {
 public:
    explicit filled_pipe(const std::string& payload) {
        if (rig_pipe(fds_, payload.size()) != 0) {
            throw std::runtime_error("task113: pipe failed");
        }
        std::size_t written = 0;
        while (written < payload.size()) {
            const auto n = rig_write(fds_[1], payload.data() + written,
                                     payload.size() - written);
            if (n <= 0) {
                rig_close(fds_[0]);
                rig_close(fds_[1]);
                throw std::runtime_error("task113: pipe write failed");
            }
            written += static_cast<std::size_t>(n);
        }
        rig_close(fds_[1]);
        fds_[1] = -1;
        read_ = rig_fdopen(fds_[0]);
        if (read_ == nullptr) {
            rig_close(fds_[0]);
            throw std::runtime_error("task113: fdopen failed");
        }
        fds_[0] = -1;
    }

    ~filled_pipe() {
        if (read_ != nullptr) std::fclose(read_);
    }

    filled_pipe(const filled_pipe&) = delete;
    filled_pipe& operator=(const filled_pipe&) = delete;

    std::FILE* get() const noexcept { return read_; }

    // Hands the read end away (an owned transfer takes it).
    std::FILE* release() noexcept {
        std::FILE* out = read_;
        read_ = nullptr;
        return out;
    }

 private:
    int fds_[2] = {-1, -1};
    std::FILE* read_ = nullptr;
};

}  // namespace httpserver_test

#endif  // TEST_UNIT_RESPONSE_SOURCE_RIG_HPP_
