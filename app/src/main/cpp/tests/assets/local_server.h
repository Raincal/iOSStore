// Tiny loopback HTTP/1.1 server for asset tests: accepts connections one at a
// time, hands the request head to a handler and writes its raw reply.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <functional>
#include <string>
#include <thread>

namespace ipa::test::assets {

class LocalServer {
public:
    // handler(request_head_lowercase, connection_fd) -> raw response (written, then closed).
    using Handler = std::function<std::string(const std::string&, int)>;

    LocalServer(size_t connections, Handler handler) {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        int yes = 1;
        ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        ::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        ::listen(listener_, 16);
        socklen_t length = sizeof(address);
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
        port_ = ntohs(address.sin_port);
        thread_ = std::thread([this, connections, handler = std::move(handler)] {
            for (size_t i = 0; i < connections && !stopped_; ++i) {
                int fd = ::accept(listener_, nullptr, nullptr);
                if (fd < 0) return;
                if (stopped_) {
                    ::close(fd);
                    return;
                }
                std::string head;
                char byte;
                while (head.size() < 65536 && ::read(fd, &byte, 1) == 1) {
                    head.push_back(char(std::tolower(static_cast<unsigned char>(byte))));
                    if (head.ends_with("\r\n\r\n")) break;
                }
                ++accepted_;
                std::string reply = handler(head, fd);
                size_t written = 0;
                while (written < reply.size()) {
                    ssize_t count = ::write(fd, reply.data() + written, reply.size() - written);
                    if (count <= 0) break;
                    written += size_t(count);
                }
                ::close(fd);
            }
        });
    }

    ~LocalServer() { join(); }

    void join() {
        if (thread_.joinable()) {
            stopped_ = true;
            // accept() is not woken by shutdown() on Darwin: connect once instead.
            int wake = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port = htons(uint16_t(port_));
            ::connect(wake, reinterpret_cast<sockaddr*>(&address), sizeof(address));
            thread_.join();
            ::close(wake);
            ::close(listener_);
        }
    }

    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }
    size_t accepted() const { return accepted_; }

private:
    int listener_ = -1;
    int port_ = 0;
    std::atomic<bool> stopped_{false};
    std::atomic<size_t> accepted_{0};
    std::thread thread_;
};

// Extracts `bytes=A-B` from a lowercase request head.
inline bool parse_range(const std::string& head, uint64_t& start, uint64_t& end) {
    size_t at = head.find("range: bytes=");
    if (at == std::string::npos) return false;
    at += 13;
    size_t dash = head.find('-', at);
    size_t eol = head.find("\r\n", at);
    start = std::stoull(head.substr(at, dash - at));
    end = std::stoull(head.substr(dash + 1, eol - dash - 1));
    return true;
}

// Serves `image` with correct 206 range replies.
inline std::string range_reply(const std::string& head, const std::string& image) {
    uint64_t start = 0, end = 0;
    if (!parse_range(head, start, end)) return "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
    end = std::min<uint64_t>(end, image.size() - 1);
    std::string body = image.substr(size_t(start), size_t(end - start + 1));
    return "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(start) + "-" +
           std::to_string(end) + "/" + std::to_string(image.size()) +
           "\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + body;
}

}  // namespace ipa::test::assets
