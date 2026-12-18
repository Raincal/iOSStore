// Random access to the pinned macOS restore archive using verified HTTP
// ranges (port of ipatool-rs src/sap_remote.rs).
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/io.h"

namespace ipa::assets::detail {

extern const char* const kRestoreUrl;

// FETCHED_BYTES: bytes received from restore-image (and ADI APK) range requests.
void record_fetched(uint64_t count);
uint64_t fetched_bytes();
// Ranged GETs issued by every RemoteFile (diagnostics).
uint64_t range_requests();

// reqwest StatusCode Display ("206 Partial Content").
std::string status_display(int status);

class RemoteFile final : public RandomAccess {
public:
    // Probes `bytes=0-0` (status 206 + Content-Range) and records the total size.
    static std::shared_ptr<RemoteFile> open(std::string url);
    static std::shared_ptr<RemoteFile> open_pinned();

    uint64_t size() const override { return size_; }
    // Ranged GET (3 attempts, Content-Range validated, cancellable). Small reads
    // are served from a read-ahead window cache to keep request counts low
    // while ZIP/AEA headers are parsed.
    size_t read_at(uint64_t offset, uint8_t* buffer, size_t size) override;

    uint64_t request_count() const { return requests_.load(); }

    static constexpr size_t kWindowSize = 64 * 1024;
    static constexpr size_t kSmallReadLimit = 8 * 1024;
    static constexpr size_t kWindowCount = 8;

private:
    RemoteFile(std::string url, uint64_t size) : url_(std::move(url)), size_(size) {}
    // Uncached ranged read of exactly `wanted` bytes (or throws).
    size_t fetch(uint64_t offset, uint8_t* data, size_t wanted);

    struct Window {
        uint64_t offset = 0;
        Bytes data;
        uint64_t last_use = 0;
    };

    std::string url_;
    uint64_t size_;
    std::atomic<uint64_t> requests_{0};
    std::mutex mutex_;
    std::vector<Window> windows_;
    uint64_t use_counter_ = 0;
};

}  // namespace ipa::assets::detail
