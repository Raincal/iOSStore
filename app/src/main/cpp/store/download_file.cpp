#include "store/download_file.h"

#include <fcntl.h>
#include <sys/stat.h>

#include "core/fmt.h"

#include "core/error.h"
#include "core/fs.h"
#include "core/json.h"
#include "core/operation.h"
#include "core/strings.h"
#include "store/serde.h"

namespace ipa::store {

namespace {

// HeaderValue::to_str: visible ASCII or tab.
bool header_text_valid(std::string_view value) {
    for (char c : value) {
        auto byte = uint8_t(c);
        if (!((byte >= 0x20 && byte < 0x7f) || byte == '\t')) return false;
    }
    return true;
}

std::string_view header_text(const http::Headers& headers, std::string_view name, std::string& storage) {
    auto value = headers.get(name);
    if (!value) bail("missing package response header");
    if (!header_text_valid(*value)) {
        Error error("failed to convert header to a str");
        throw error.context("invalid package response header");
    }
    storage = *value;
    return storage;
}

std::string_view content_range_value(std::string_view header) {
    size_t space = header.find(' ');
    if (space == std::string_view::npos) bail("invalid package Content-Range unit");
    if (!str::iequals(header.substr(0, space), "bytes")) bail("invalid package Content-Range unit");
    return header.substr(space + 1);
}

std::string sha256_hex_of(const crypto::Sha256& hash) {
    crypto::Sha256 copy = hash;
    auto digest = copy.finish();
    return hex_lower(BytesView(digest.data(), digest.size()));
}

std::pair<uint64_t, crypto::Sha256> digest_file(const std::string& package) {
    fs::File file = fs::File::open_read(package);
    crypto::Sha256 hash;
    uint64_t length = 0;
    std::vector<uint8_t> buffer(64 * 1024);
    for (;;) {
        op::check();
        size_t count = file.read(buffer.data(), buffer.size());
        if (count == 0) break;
        hash.update(buffer.data(), count);
        length += count;
    }
    return {length, hash};
}

class ProgressReporter {
public:
    void update(uint64_t current, std::optional<uint64_t> total) {
        op::progress(op::Stage::Downloading, current, total);
    }
};

fs::File open_partial(const std::string& destination, const char* context) {
    int fd = ::open(destination.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        Error error = Error::io(ipa::fmt("open {}", destination), errno);
        throw error.context(context);
    }
    return fs::File(fd);
}

uint64_t download_cancellable(Transport& transport, const std::string& url_text, const std::string& destination) {
    op::check();
    std::optional<std::string> identity;
    if (auto scope = op::transfer_identity()) identity = resume_identity(*scope, url_text);
    Url url = with_context("invalid package URL", [&] { return Url::parse(url_text); });
    if (url.scheme() != "http" && url.scheme() != "https") bail("package URL must use HTTP or HTTPS");
    if (identity) {
        auto meta = fs::symlink_metadata(destination);
        if (meta && !meta->is_file()) bail("partial package must be a regular file");
    }
    fs::File file = open_partial(destination, "open partial package");
    std::optional<std::pair<ResumeCheckpoint, crypto::Sha256>> checkpoint;
    if (identity) checkpoint = load_resume_checkpoint(destination, *identity);
    uint64_t actual_size = file.size();
    uint64_t local_size = (!identity || checkpoint) ? actual_size : 0;
    http::Headers headers;
    headers.set("Accept-Encoding", "identity");
    headers.set("Range", ipa::fmt("bytes={}-", local_size));
    if (checkpoint) {
        if (!valid_header_value(checkpoint->first.validator)) bail("failed to parse header value");
        headers.set("If-Range", checkpoint->first.validator);
    }
    std::unique_ptr<http::StreamResponse> response = transport.stream_get(url, headers, std::nullopt, true);
    std::optional<std::string> validator = resume_validator(response->headers);
    if (checkpoint && response->status != 200 && validator != checkpoint->first.validator) {
        try {
            fs::remove_file(resume_checkpoint_path(destination));
        } catch (const Error&) {
        }
        bail("package validator changed; restart the transfer");
    }
    RangePlan plan = response_range_headers(response->status, response->headers, local_size);
    if (plan.complete) {
        if (identity && !checkpoint) bail("cannot accept completed transfer without a verified checkpoint");
        if (checkpoint && checkpoint->first.total && *checkpoint->first.total != plan.complete_size) {
            try {
                fs::remove_file(resume_checkpoint_path(destination));
            } catch (const Error&) {
            }
            bail("completed package length changed; restart the transfer");
        }
        return plan.complete_size;
    }
    uint64_t offset = plan.offset;
    if (response->status == 206 && checkpoint && checkpoint->first.total && checkpoint->first.total != plan.total) {
        try {
            fs::remove_file(resume_checkpoint_path(destination));
        } catch (const Error&) {
        }
        bail("package total length changed; restart the transfer");
    }
    op::check();
    crypto::Sha256 hash;
    if (offset != 0 && checkpoint) hash = checkpoint->second;
    if (offset == 0) file.truncate(0);
    file.seek(int64_t(offset), SEEK_SET);
    ProgressReporter progress;
    uint64_t written = 0;
    progress.update(offset, plan.total);
    std::optional<Error> transfer_error;
    try {
        std::vector<uint8_t> buffer(64 * 1024);
        for (;;) {
            size_t count = response->read(buffer.data(), buffer.size());
            if (count == 0) break;
            op::check();
            if (plan.length && count > *plan.length - written) bail("package download exceeds the advertised range");
            file.write_all(buffer.data(), count);
            hash.update(buffer.data(), count);
            written += count;
            progress.update(offset + written, plan.total);
        }
    } catch (...) {
        transfer_error = current_error();
    }
    std::optional<Error> checkpoint_error;
    try {
        file.sync();
        if (identity) save_resume_checkpoint(destination, *identity, validator, offset + written, plan.total, hash);
    } catch (...) {
        checkpoint_error = current_error();
    }
    if (transfer_error) throw *transfer_error;
    if (checkpoint_error) throw *checkpoint_error;
    if ((plan.length && written != *plan.length) || (plan.total && offset + written != *plan.total)) {
        bail("package download is incomplete");
    }
    return offset + written;
}

uint64_t download_plain(Transport& transport, const std::string& url_text, const std::string& destination) {
    op::check();
    Url url = with_context("invalid package URL", [&] { return Url::parse(url_text); });
    if (url.scheme() != "https" && url.scheme() != "http") bail("package URL must use HTTP or HTTPS");
    fs::File file = with_context_lazy([&] { return ipa::fmt("open partial package {}", destination); },
                                      [&] { return open_partial(destination, "open partial package"); });
    uint64_t local_size = file.size();
    http::Headers headers;
    headers.set("Accept-Encoding", "identity");
    headers.set("Range", ipa::fmt("bytes={}-", local_size));
    std::unique_ptr<http::StreamResponse> response = transport.stream_get(url, headers, std::nullopt, false);
    ProgressReporter progress;
    RangePlan plan = response_range_headers(response->status, response->headers, local_size);
    if (plan.complete) {
        progress.update(plan.complete_size, plan.complete_size);
        return plan.complete_size;
    }
    if (response->status == 200) with_context("restart package download", [&] { file.truncate(0); });
    with_context("seek partial package", [&] { file.seek(int64_t(plan.offset), SEEK_SET); });
    progress.update(plan.offset, plan.total);
    uint64_t written = 0;
    std::vector<uint8_t> buffer(64 * 1024);
    for (;;) {
        op::check();
        size_t want = buffer.size();
        if (plan.length) want = size_t(std::min<uint64_t>(want, *plan.length - written));
        if (want == 0) break;
        size_t count = with_context("read package download", [&] { return response->read(buffer.data(), want); });
        op::check();
        if (count == 0) break;
        with_context("write package download", [&] { file.write_all(buffer.data(), count); });
        written += count;
        progress.update(plan.offset + written, plan.total);
    }
    if ((plan.length && written != *plan.length) || (plan.total && plan.offset + written != *plan.total)) {
        bail("package download is incomplete");
    }
    return plan.offset + written;
}

}  // namespace

std::string resume_checkpoint_path(const std::string& package) { return package + ".resume.json"; }

// The identity binds a checkpoint to the account/app/version scope and to the
// package's location (scheme://host/path). The query string is left out on
// purpose: Apple signs every download URL with a fresh per-request access key,
// so including it (as ipatool-rs did) made a retried download restart from zero
// every time. Content identity is still enforced by the If-Range validator
// (ETag) and the SHA-256 digest of the partial file.
std::string resume_identity(std::string_view scope, std::string_view url) {
    url = url.substr(0, url.find_first_of("?#"));
    crypto::Sha256 hash;
    uint8_t length[8];
    store_le64(length, uint64_t(scope.size()));
    hash.update(length, 8);
    hash.update(scope);
    hash.update(url);
    auto digest = hash.finish();
    return hex_lower(BytesView(digest.data(), digest.size()));
}

std::optional<std::string> resume_validator(const http::Headers& headers) {
    std::optional<std::string> value;
    if (auto etag = headers.get("ETag");
        etag && etag->size() >= 2 && header_text_valid(*etag) && etag->starts_with('"') && etag->ends_with('"')) {
        value = etag;
    } else if (auto modified = headers.get("Last-Modified"); modified && header_text_valid(*modified)) {
        value = modified;
    }
    if (value && value->empty()) return std::nullopt;
    return value;
}

std::optional<std::pair<ResumeCheckpoint, crypto::Sha256>> load_resume_checkpoint(const std::string& package,
                                                                                const std::string& identity) {
    std::string sidecar = resume_checkpoint_path(package);
    std::optional<fs::Metadata> meta;
    try {
        meta = fs::symlink_metadata(sidecar);
    } catch (const Error&) {
        return std::nullopt;
    }
    if (!meta || !meta->is_file() || meta->size > 4096) return std::nullopt;
    Bytes bytes = fs::read_file(sidecar);
    ResumeCheckpoint record;
    uint64_t schema = 0;
    try {
        Json value = Json::parse(to_string(bytes));
        serde::object(value);
        schema = serde::required_u64(value, "schema");
        if (schema > UINT32_MAX) bail("invalid value");
        record.identity = serde::required_string(value, "identity");
        record.validator = serde::required_string(value, "validator");
        if (const Json* total = value.get("total"); total && !total->is_null()) {
            auto parsed = total->as_u64();
            if (!parsed) bail("invalid type");
            record.total = *parsed;
        }
        record.length = serde::required_u64(value, "length");
        record.digest = serde::required_string(value, "digest");
    } catch (const Error&) {
        return std::nullopt;
    }
    if (schema != 1 || record.identity != identity || record.validator.empty()) return std::nullopt;
    auto [length, hash] = digest_file(package);
    if (length != record.length || sha256_hex_of(hash) != record.digest) return std::nullopt;
    return std::pair{std::move(record), hash};
}

void save_resume_checkpoint(const std::string& package, const std::string& identity,
                            const std::optional<std::string>& validator, uint64_t length,
                            std::optional<uint64_t> total, const crypto::Sha256& hash) {
    std::string sidecar = resume_checkpoint_path(package);
    if (!validator) {
        fs::remove_file(sidecar);
        return;
    }
    std::string record = ipa::fmt("{{\"schema\":1,\"identity\":{},\"validator\":{},\"total\":{},\"length\":{},\"digest\":{}}}\n",
                                     json_quote(identity), json_quote(*validator),
                                     total ? std::to_string(*total) : std::string("null"), length,
                                     json_quote(sha256_hex_of(hash)));
    std::string parent = fs::parent(package);
    fs::TempFile output = fs::TempFile::create_in(parent, ".tmp");
    output.file().write_all(reinterpret_cast<const uint8_t*>(record.data()), record.size());
    output.file().sync();
    output.persist(sidecar);
}

RangePlan response_range_headers(int status, const http::Headers& headers, uint64_t local_size) {
    std::optional<uint64_t> content_length;
    if (auto value = headers.get("Content-Length")) {
        if (!header_text_valid(*value)) {
            Error error("failed to convert header to a str");
            throw error.context("invalid package Content-Length");
        }
        content_length = require_u64(*value, "invalid package Content-Length");
    }
    RangePlan plan;
    switch (status) {
        case 200:
            plan.offset = 0;
            plan.length = content_length;
            plan.total = content_length;
            return plan;
        case 206: {
            std::string storage;
            std::string_view span = content_range_value(header_text(headers, "Content-Range", storage));
            size_t slash = span.find('/');
            if (slash == std::string_view::npos) bail("invalid package Content-Range total");
            std::string_view bounds = span.substr(0, slash);
            std::string_view total_text = span.substr(slash + 1);
            size_t dash = bounds.find('-');
            if (dash == std::string_view::npos) bail("invalid package Content-Range bounds");
            uint64_t start = require_u64(bounds.substr(0, dash), "invalid package range start");
            uint64_t end = require_u64(bounds.substr(dash + 1), "invalid package range end");
            uint64_t total = require_u64(total_text, "invalid package range total");
            if (start != local_size || end < start || end >= total) {
                bail("package Content-Range does not match partial file");
            }
            uint64_t length = end - start + 1;
            if (content_length && *content_length != length) {
                bail("package Content-Length does not match Content-Range");
            }
            plan.offset = start;
            plan.length = length;
            plan.total = total;
            return plan;
        }
        case 416: {
            std::string storage;
            std::string_view value = content_range_value(header_text(headers, "Content-Range", storage));
            if (value != ipa::fmt("*/{}", local_size)) bail("rejected package range does not match partial file");
            plan.complete = true;
            plan.complete_size = local_size;
            return plan;
        }
        default:
            bail(ipa::fmt("unexpected package download status: {}", status));
    }
}

uint64_t download_file_with_transport(Transport& transport, const std::string& url, const std::string& destination) {
    if (op::is_active()) return download_cancellable(transport, url, destination);
    return download_plain(transport, url, destination);
}

uint64_t download_file(const std::string& url, const std::string& destination) {
    std::shared_ptr<Transport> transport = Transport::create();
    return download_file_with_transport(*transport, url, destination);
}

}  // namespace ipa::store
