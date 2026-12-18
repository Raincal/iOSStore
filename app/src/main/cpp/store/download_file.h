// Stream Store packages to disk, preserving validated partial downloads
// (download_file.rs + download_file_resume.rs).
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/crypto.h"
#include "core/http.h"
#include "store/transport.h"

namespace ipa::store {

// "<package>.resume.json"
std::string resume_checkpoint_path(const std::string& package);
// sha256(le64(len(scope)) || scope || url) as lowercase hex.
std::string resume_identity(std::string_view scope, std::string_view url);
// ETag when quoted, else Last-Modified; nullopt when empty/missing.
std::optional<std::string> resume_validator(const http::Headers& headers);

struct ResumeCheckpoint {
    std::string identity;
    std::string validator;
    std::optional<uint64_t> total;
    uint64_t length = 0;
    std::string digest;
};
// Loads a checkpoint whose digest matches the partial file; returns the running hash too.
std::optional<std::pair<ResumeCheckpoint, crypto::Sha256>> load_resume_checkpoint(const std::string& package,
                                                                                const std::string& identity);
void save_resume_checkpoint(const std::string& package, const std::string& identity,
                            const std::optional<std::string>& validator, uint64_t length,
                            std::optional<uint64_t> total, const crypto::Sha256& hash);

struct RangePlan {
    bool complete = false;
    uint64_t complete_size = 0;
    uint64_t offset = 0;
    std::optional<uint64_t> length;
    std::optional<uint64_t> total;
};
RangePlan response_range_headers(int status, const http::Headers& headers, uint64_t local_size);

// download_file_with_transport: resumes into `destination` through the Store
// transport (cookies). Uses the cancellable checkpointed path when an operation
// is active.
uint64_t download_file_with_transport(Transport& transport, const std::string& url, const std::string& destination);
// download_file: a cookie-less transport.
uint64_t download_file(const std::string& url, const std::string& destination);

}  // namespace ipa::store
