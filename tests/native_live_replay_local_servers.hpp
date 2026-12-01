// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../runner/json.hpp"
#include "../runner/transport.hpp"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace pineforge::live::replay_test {

inline bool supports_ws_runtime() {
    const auto* info = curl_version_info(CURLVERSION_NOW);
    if (!info || info->version_num < 0x080e01) return false;
    for (const char* const* p = info->protocols; p && *p; ++p) {
        if (std::string_view(*p) == "ws") return true;
    }
    return false;
}

inline int bind_loopback_listener(unsigned short& port_out) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) throw std::runtime_error("loopback test socket() failed");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(0);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 64) != 0) {
        ::close(fd);
        throw std::runtime_error("loopback test bind()/listen() failed");
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        throw std::runtime_error("loopback test getsockname() failed");
    }
    port_out = ntohs(addr.sin_port);
    return fd;
}

inline void send_all_bytes(int fd, std::string_view bytes) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto sent = ::send(fd, bytes.data() + offset, bytes.size() - offset,
#ifdef MSG_NOSIGNAL
                                 MSG_NOSIGNAL
#else
                                 0
#endif
        );
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return;
        offset += static_cast<std::size_t>(sent);
    }
}

inline bool recv_exact_bytes(int fd, char* dst, std::size_t length, int timeout_ms = 10000) {
    std::size_t got = 0;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (got < length) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        pollfd pfd{fd, POLLIN, 0};
        const int rc = ::poll(&pfd, 1, static_cast<int>(std::max<std::int64_t>(1, rem.count())));
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return false;
        const auto n = ::recv(fd, dst + got, length - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        got += static_cast<std::size_t>(n);
    }
    return true;
}

inline std::string ascii_lower(std::string value) {
    for (char& ch : value) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

inline std::string trim_ascii(std::string_view value) {
    std::size_t first = 0;
    while (first < value.size() && (value[first] == ' ' || value[first] == '\t' || value[first] == '\r')) {
        ++first;
    }
    std::size_t last = value.size();
    while (last > first && (value[last - 1] == ' ' || value[last - 1] == '\t' || value[last - 1] == '\r')) {
        --last;
    }
    return std::string(value.substr(first, last - first));
}

struct ParsedHttpRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> headers;  // lower-cased header names
    std::string body;
};

inline bool read_http_request(int fd, ParsedHttpRequest& out, int timeout_ms = 10000) {
    std::string raw;
    char ch = 0;
    while (raw.find("\r\n\r\n") == std::string::npos) {
        if (!recv_exact_bytes(fd, &ch, 1, timeout_ms)) return false;
        raw.push_back(ch);
        if (raw.size() > 65536) return false;
    }
    const auto line_end = raw.find("\r\n");
    if (line_end == std::string::npos) return false;
    const std::string request_line = raw.substr(0, line_end);
    const auto sp1 = request_line.find(' ');
    const auto sp2 = sp1 == std::string::npos ? std::string::npos : request_line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
    out.method = request_line.substr(0, sp1);
    out.path = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
    out.headers.clear();
    std::size_t pos = line_end + 2;
    const std::size_t header_end = raw.find("\r\n\r\n");
    while (pos < header_end) {
        const auto next = raw.find("\r\n", pos);
        const std::string line = raw.substr(pos, next - pos);
        const auto colon = line.find(':');
        if (colon != std::string::npos) {
            out.headers[ascii_lower(trim_ascii(std::string_view(line).substr(0, colon)))] =
                trim_ascii(std::string_view(line).substr(colon + 1));
        }
        pos = next + 2;
    }
    out.body.clear();
    const auto cl = out.headers.find("content-length");
    if (cl != out.headers.end()) {
        const std::size_t len = static_cast<std::size_t>(std::stoull(cl->second));
        if (len > 4 * 1024 * 1024) return false;
        out.body.resize(len);
        if (len > 0 && !recv_exact_bytes(fd, out.body.data(), len, timeout_ms)) return false;
    }
    return true;
}

inline std::string ws_frame(unsigned char opcode, std::string_view payload, bool final_frame = true) {
    std::string out;
    out.push_back(static_cast<char>(opcode | (final_frame ? 0x80u : 0x00u)));
    if (payload.size() < 126) {
        out.push_back(static_cast<char>(payload.size()));
    } else if (payload.size() < 65536) {
        out.push_back(static_cast<char>(126));
        out.push_back(static_cast<char>((payload.size() >> 8) & 0xffu));
        out.push_back(static_cast<char>(payload.size() & 0xffu));
    } else {
        out.push_back(static_cast<char>(127));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<char>((static_cast<std::uint64_t>(payload.size()) >> shift) & 0xffu));
        }
    }
    out.append(payload.data(), payload.size());
    return out;
}

inline bool ws_read_client_frame(int fd, unsigned char& opcode_out, std::string& body_out,
                                 int timeout_ms = 10000) {
    char header[2]{};
    if (!recv_exact_bytes(fd, header, 2, timeout_ms)) return false;
    opcode_out = static_cast<unsigned char>(header[0]);
    const unsigned char second = static_cast<unsigned char>(header[1]);
    if ((second & 0x80u) == 0) return false;
    std::uint64_t len = second & 0x7fu;
    if (len == 126 || len == 127) {
        const std::size_t ext_len = (len == 126) ? 2 : 8;
        char ext[8]{};
        if (!recv_exact_bytes(fd, ext, ext_len, timeout_ms)) return false;
        len = 0;
        for (std::size_t i = 0; i < ext_len; ++i) {
            len = (len << 8) | static_cast<unsigned char>(ext[i]);
        }
    }
    if (len > 2 * 1024 * 1024) return false;
    char mask[4]{};
    if (!recv_exact_bytes(fd, mask, 4, timeout_ms)) return false;
    body_out.resize(static_cast<std::size_t>(len));
    if (len > 0 && !recv_exact_bytes(fd, body_out.data(), static_cast<std::size_t>(len), timeout_ms)) {
        return false;
    }
    for (std::size_t i = 0; i < body_out.size(); ++i) {
        body_out[i] ^= mask[i % 4];
    }
    return true;
}

inline std::string ws_accept_value(const std::string& client_key) {
    const std::string seed = client_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned len = 0;
    if (EVP_Digest(seed.data(), seed.size(), digest.data(), &len, EVP_sha1(), nullptr) != 1) {
        throw std::runtime_error("SHA1 digest failed in local WS test server");
    }
    std::array<unsigned char, 64> encoded{};
    const int encoded_len = EVP_EncodeBlock(encoded.data(), digest.data(), static_cast<int>(len));
    if (encoded_len <= 0) throw std::runtime_error("Base64 encode failed in local WS test server");
    return std::string(reinterpret_cast<char*>(encoded.data()), static_cast<std::size_t>(encoded_len));
}

class LocalHttpSnapshotServer {
    int listener_ = -1;
    int wake_[2] = {-1, -1};
    unsigned short port_ = 0;
    std::vector<std::string> snapshots_;
    std::atomic<bool> stop_{false};
    std::atomic<std::size_t> requests_{0};
    std::thread thread_;

    void serve() noexcept {
        while (!stop_.load()) {
            pollfd pfds[2] = {{listener_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
            const int rc = ::poll(pfds, 2, -1);
            if (rc < 0 && errno == EINTR) continue;
            if (rc <= 0 || (pfds[1].revents & POLLIN) || stop_.load()) break;
            if ((pfds[0].revents & POLLIN) == 0) continue;
            const int client = ::accept(listener_, nullptr, nullptr);
            if (client < 0) continue;
#ifdef SO_NOSIGPIPE
            int on = 1;
            ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
            ParsedHttpRequest req;
            if (read_http_request(client, req, 5000)) {
                static const std::string kEmpty;
                const std::size_t idx = requests_.fetch_add(1);
                const std::string& body =
                    snapshots_.empty() ? kEmpty : snapshots_[std::min(idx, snapshots_.size() - 1)];
                const std::string resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/x-ndjson\r\n"
                    "Content-Length: " + std::to_string(body.size()) + "\r\n"
                    "Connection: close\r\n\r\n";
                send_all_bytes(client, resp);
                send_all_bytes(client, body);
            }
            ::close(client);
        }
    }

public:
    explicit LocalHttpSnapshotServer(std::vector<std::string> snapshots)
        : snapshots_(std::move(snapshots)) {
        if (::pipe(wake_) != 0) throw std::runtime_error("snapshot server pipe() failed");
        try {
            listener_ = bind_loopback_listener(port_);
        } catch (...) {
            ::close(wake_[0]);
            ::close(wake_[1]);
            throw;
        }
        thread_ = std::thread([this] { serve(); });
    }
    ~LocalHttpSnapshotServer() { stop(); }
    LocalHttpSnapshotServer(const LocalHttpSnapshotServer&) = delete;
    LocalHttpSnapshotServer& operator=(const LocalHttpSnapshotServer&) = delete;

    std::string url(const std::string& path = "/snapshot") const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }
    std::size_t request_count() const { return requests_.load(); }

    void stop() {
        if (!stop_.exchange(true)) {
            const char byte = 1;
            if (wake_[1] >= 0) (void)::write(wake_[1], &byte, 1);
        }
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) { ::close(listener_); listener_ = -1; }
        if (wake_[0] >= 0) { ::close(wake_[0]); wake_[0] = -1; }
        if (wake_[1] >= 0) { ::close(wake_[1]); wake_[1] = -1; }
    }
};

class LocalWebSocketServer {
    int listener_ = -1;
    int wake_[2] = {-1, -1};
    unsigned short port_ = 0;
    std::vector<std::string> frames_;
    bool expect_subscription_ = false;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    unsigned char sub_opcode_ = 0;
    std::string sub_body_;
    std::string error_;
    std::thread thread_;

    void serve() noexcept {
        int client = -1;
        try {
            while (!stop_.load()) {
                pollfd pfds[2] = {{listener_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
                const int rc = ::poll(pfds, 2, -1);
                if (rc < 0 && errno == EINTR) continue;
                if (rc <= 0 || (pfds[1].revents & POLLIN) || stop_.load()) return;
                if (pfds[0].revents & POLLIN) {
                    client = ::accept(listener_, nullptr, nullptr);
                    break;
                }
            }
            if (client < 0) return;
#ifdef SO_NOSIGPIPE
            int on = 1;
            ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
            ParsedHttpRequest req;
            if (!read_http_request(client, req, 10000)) {
                throw std::runtime_error("local WS server failed to read upgrade request");
            }
            const auto key_it = req.headers.find("sec-websocket-key");
            if (key_it == req.headers.end() || key_it->second.empty()) {
                throw std::runtime_error("local WS server missing Sec-WebSocket-Key");
            }
            const std::string accept = ws_accept_value(key_it->second);
            send_all_bytes(client,
                           "HTTP/1.1 101 Switching Protocols\r\n"
                           "Upgrade: websocket\r\n"
                           "Connection: Upgrade\r\n"
                           "Sec-WebSocket-Accept: " + accept + "\r\n\r\n");
            if (expect_subscription_) {
                unsigned char op = 0;
                std::string body;
                if (!ws_read_client_frame(client, op, body, 10000)) {
                    throw std::runtime_error("local WS server failed to read subscription frame");
                }
                std::lock_guard<std::mutex> lock(mutex_);
                sub_opcode_ = op;
                sub_body_ = std::move(body);
            }
            for (const auto& bytes : frames_) {
                if (stop_.load()) break;
                send_all_bytes(client, bytes);
            }
            // Hold connection open until peer disconnects or teardown runs,
            // draining any automatic PONG/CLOSE frames from libcurl.
            char sink[512];
            while (!stop_.load()) {
                pollfd pfds[2] = {{client, POLLIN, 0}, {wake_[0], POLLIN, 0}};
                const int rc = ::poll(pfds, 2, -1);
                if (rc < 0 && errno == EINTR) continue;
                if (rc <= 0 || (pfds[1].revents & POLLIN) || stop_.load()) break;
                if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                    const auto n = ::recv(client, sink, sizeof(sink), 0);
                    if (n <= 0) break;
                }
            }
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lock(mutex_);
            error_ = e.what();
        }
        if (client >= 0) ::close(client);
    }

public:
    LocalWebSocketServer(std::vector<std::string> frames, bool expect_subscription)
        : frames_(std::move(frames)), expect_subscription_(expect_subscription) {
        if (::pipe(wake_) != 0) throw std::runtime_error("WS server pipe() failed");
        try {
            listener_ = bind_loopback_listener(port_);
        } catch (...) {
            ::close(wake_[0]);
            ::close(wake_[1]);
            throw;
        }
        thread_ = std::thread([this] { serve(); });
    }
    ~LocalWebSocketServer() { stop(); }
    LocalWebSocketServer(const LocalWebSocketServer&) = delete;
    LocalWebSocketServer& operator=(const LocalWebSocketServer&) = delete;

    std::string url(const std::string& path = "/stream") const {
        return "ws://127.0.0.1:" + std::to_string(port_) + path;
    }

    void stop() {
        if (!stop_.exchange(true)) {
            const char byte = 1;
            if (wake_[1] >= 0) (void)::write(wake_[1], &byte, 1);
        }
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) { ::close(listener_); listener_ = -1; }
        if (wake_[0] >= 0) { ::close(wake_[0]); wake_[0] = -1; }
        if (wake_[1] >= 0) { ::close(wake_[1]); wake_[1] = -1; }
    }

    std::string error() {
        std::lock_guard<std::mutex> lock(mutex_);
        return error_;
    }
    std::pair<unsigned char, std::string> subscription() {
        std::lock_guard<std::mutex> lock(mutex_);
        return {sub_opcode_, sub_body_};
    }
};

struct WebhookReceipt {
    std::string path;
    int status = 0;
    std::string body;
    std::string event_id;
    std::string idempotency_key;
    std::string signature;
    std::uint64_t sequence = 0;
};

class LocalWebhookReceiver {
    int listener_ = -1;
    int wake_[2] = {-1, -1};
    unsigned short port_ = 0;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::map<std::string, std::string> path_hmac_;
    std::map<std::string, std::set<std::uint64_t>> fail_seqs_;
    std::map<std::string, std::size_t> fail_first_remaining_;
    std::vector<WebhookReceipt> receipts_;
    std::vector<std::string> errors_;
    std::thread thread_;

    void handle_client(int client) noexcept {
        try {
            ParsedHttpRequest req;
            if (!read_http_request(client, req, 10000)) return;
            WebhookReceipt receipt;
            receipt.path = req.path;
            receipt.body = req.body;
            if (const auto it = req.headers.find("x-pineforge-event-id"); it != req.headers.end()) {
                receipt.event_id = it->second;
            }
            if (const auto it = req.headers.find("idempotency-key"); it != req.headers.end()) {
                receipt.idempotency_key = it->second;
            }
            if (const auto it = req.headers.find("x-pineforge-signature"); it != req.headers.end()) {
                receipt.signature = it->second;
            }
            std::string validation_error;
            if (req.method != "POST") {
                validation_error = "expected POST webhook method, got " + req.method;
            } else {
                const auto parsed = parse_json(req.body);
                receipt.sequence = parsed.at("sequence").integer<std::uint64_t>();
                const std::string expected_eid = parsed.at("event_id").text();
                const std::string expected_key =
                    parsed.find("delivery_id") ? parsed.at("delivery_id").text() : expected_eid;
                if (receipt.event_id != expected_eid) {
                    validation_error = "X-PineForge-Event-Id header mismatch";
                } else if (receipt.idempotency_key != expected_key) {
                    validation_error = "Idempotency-Key header mismatch";
                }
            }
            int status = 204;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const auto hmac_it = path_hmac_.find(req.path);
                if (validation_error.empty() && hmac_it != path_hmac_.end() && !hmac_it->second.empty()) {
                    const std::string expected_sig =
                        "sha256=" + hmac_sha256_hex(hmac_it->second, req.body);
                    if (receipt.signature != expected_sig) {
                        validation_error = "X-PineForge-Signature HMAC mismatch on " + req.path;
                    }
                }
                if (!validation_error.empty()) errors_.push_back(validation_error);
                bool should_fail = false;
                if (const auto sit = fail_seqs_.find(req.path); sit != fail_seqs_.end()) {
                    if (sit->second.count(receipt.sequence)) should_fail = true;
                }
                if (!should_fail) {
                    if (auto fit = fail_first_remaining_.find(req.path);
                        fit != fail_first_remaining_.end() && fit->second > 0) {
                        --fit->second;
                        should_fail = true;
                    }
                }
                status = should_fail ? 500 : 204;
                receipt.status = status;
                receipts_.push_back(std::move(receipt));
            }
            const std::string resp =
                "HTTP/1.1 " + std::string(status == 204 ? "204 No Content" : "500 Internal Server Error") +
                "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send_all_bytes(client, resp);
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lock(mutex_);
            errors_.push_back(e.what());
        }
    }

    void serve() noexcept {
        while (!stop_.load()) {
            pollfd pfds[2] = {{listener_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
            const int rc = ::poll(pfds, 2, -1);
            if (rc < 0 && errno == EINTR) continue;
            if (rc <= 0 || (pfds[1].revents & POLLIN) || stop_.load()) break;
            if ((pfds[0].revents & POLLIN) == 0) continue;
            const int client = ::accept(listener_, nullptr, nullptr);
            if (client < 0) continue;
#ifdef SO_NOSIGPIPE
            int on = 1;
            ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
            handle_client(client);
            ::close(client);
        }
    }

public:
    LocalWebhookReceiver() {
        if (::pipe(wake_) != 0) throw std::runtime_error("webhook receiver pipe() failed");
        try {
            listener_ = bind_loopback_listener(port_);
        } catch (...) {
            ::close(wake_[0]);
            ::close(wake_[1]);
            throw;
        }
        thread_ = std::thread([this] { serve(); });
    }
    ~LocalWebhookReceiver() { stop(); }
    LocalWebhookReceiver(const LocalWebhookReceiver&) = delete;
    LocalWebhookReceiver& operator=(const LocalWebhookReceiver&) = delete;

    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }

    void set_path_hmac(const std::string& path, const std::string& value) {
        std::lock_guard<std::mutex> lock(mutex_);
        path_hmac_[path] = value;
    }
    void set_fail_sequences(const std::string& path, std::set<std::uint64_t> seqs) {
        std::lock_guard<std::mutex> lock(mutex_);
        fail_seqs_[path] = std::move(seqs);
    }
    void set_fail_first_n(const std::string& path, std::size_t count) {
        std::lock_guard<std::mutex> lock(mutex_);
        fail_first_remaining_[path] = count;
    }
    void clear_failures() {
        std::lock_guard<std::mutex> lock(mutex_);
        fail_seqs_.clear();
        fail_first_remaining_.clear();
    }
    std::vector<WebhookReceipt> receipts() {
        std::lock_guard<std::mutex> lock(mutex_);
        return receipts_;
    }
    std::vector<std::string> errors() {
        std::lock_guard<std::mutex> lock(mutex_);
        return errors_;
    }
    void stop() {
        if (!stop_.exchange(true)) {
            const char byte = 1;
            if (wake_[1] >= 0) (void)::write(wake_[1], &byte, 1);
        }
        if (thread_.joinable()) thread_.join();
        if (listener_ >= 0) { ::close(listener_); listener_ = -1; }
        if (wake_[0] >= 0) { ::close(wake_[0]); wake_[0] = -1; }
        if (wake_[1] >= 0) { ::close(wake_[1]); wake_[1] = -1; }
    }
};

class InteractiveRunner {
    pid_t pid_ = -1;
    int stdin_fd_ = -1;
    std::filesystem::path stdout_path_;
    std::filesystem::path stderr_path_;

public:
    InteractiveRunner(const std::vector<std::string>& command,
                      const std::filesystem::path& workdir,
                      const std::string& tag,
                      const std::vector<std::pair<std::string, std::string>>& extra_env = {})
        : stdout_path_(workdir / (tag + ".stdout")),
          stderr_path_(workdir / (tag + ".stderr")) {
        int in_pipe[2] = {-1, -1};
        if (::pipe(in_pipe) != 0) throw std::runtime_error("interactive stdin pipe failed");
        const int out_fd = ::open(stdout_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int err_fd = ::open(stderr_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (out_fd < 0 || err_fd < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            if (out_fd >= 0) ::close(out_fd);
            if (err_fd >= 0) ::close(err_fd);
            throw std::runtime_error("interactive child output open failed");
        }
        std::vector<std::string> owned = command;
        std::vector<char*> argv;
        argv.reserve(owned.size() + 1);
        for (auto& arg : owned) argv.push_back(arg.data());
        argv.push_back(nullptr);

        std::vector<std::string> env_storage;
        std::vector<char*> envp;
        if (!extra_env.empty()) {
            std::set<std::string> overrides;
            for (const auto& [k, v] : extra_env) overrides.insert(k);
            for (char** p = environ; p && *p; ++p) {
                std::string_view entry(*p);
                const auto eq = entry.find('=');
                const std::string name(eq == std::string_view::npos ? entry : entry.substr(0, eq));
                if (!overrides.count(name)) envp.push_back(*p);
            }
            env_storage.reserve(extra_env.size());
            for (const auto& [k, v] : extra_env) {
                env_storage.push_back(k + "=" + v);
                envp.push_back(env_storage.back().data());
            }
            envp.push_back(nullptr);
        }

        pid_ = ::fork();
        if (pid_ < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_fd); ::close(err_fd);
            throw std::runtime_error("interactive fork failed");
        }
        if (pid_ == 0) {
            if (::dup2(in_pipe[0], STDIN_FILENO) < 0 ||
                ::dup2(out_fd, STDOUT_FILENO) < 0 ||
                ::dup2(err_fd, STDERR_FILENO) < 0) {
                _exit(126);
            }
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_fd); ::close(err_fd);
            ::execve(argv[0], argv.data(), envp.empty() ? environ : envp.data());
            _exit(127);
        }
        ::close(in_pipe[0]);
        ::close(out_fd);
        ::close(err_fd);
        stdin_fd_ = in_pipe[1];
    }

    ~InteractiveRunner() {
        close_stdin();
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }
    InteractiveRunner(const InteractiveRunner&) = delete;
    InteractiveRunner& operator=(const InteractiveRunner&) = delete;

    void write_stdin(std::string_view bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto n = ::write(stdin_fd_, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("interactive stdin write failed");
            offset += static_cast<std::size_t>(n);
        }
    }
    void close_stdin() {
        if (stdin_fd_ >= 0) {
            ::close(stdin_fd_);
            stdin_fd_ = -1;
        }
    }
    bool exited() const {
        if (pid_ <= 0) return true;
        siginfo_t info{};
        int rc = 0;
        do {
            info = {};
            rc = ::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT);
        } while (rc < 0 && errno == EINTR);
        return rc == 0 && info.si_pid == pid_;
    }
    int wait_exit() {
        int status = 0;
        pid_t w = -1;
        do { w = ::waitpid(pid_, &status, 0); } while (w < 0 && errno == EINTR);
        pid_ = -1;
        if (w < 0) throw std::runtime_error("interactive waitpid failed");
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    std::string stdout_text() const {
        std::ifstream in(stdout_path_);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    std::string stderr_text() const {
        std::ifstream in(stderr_path_);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
};

}  // namespace pineforge::live::replay_test
