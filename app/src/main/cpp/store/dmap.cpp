#include "store/dmap.h"

#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"

namespace ipa::store::dmap {

namespace {

constexpr size_t kMaxDepth = 16;

bool is_container(std::string_view name) {
    for (std::string_view container : {"adbs", "adsr", "aply", "avdb", "mbcl", "mccr", "mcty", "mdcl", "mlcl", "mlit",
                                       "mlog", "msrv", "mupd"}) {
        if (name == container) return true;
    }
    return false;
}

void walk_at_depth(BytesView data, size_t depth, const Visitor& visit) {
    if (depth > kMaxDepth) bail("DMAP nesting is too deep");
    size_t offset = 0;
    while (offset < data.size()) {
        if (data.size() - offset < 8) bail(ipa::fmt("truncated DMAP tag header at byte {}", offset));
        std::string_view name(reinterpret_cast<const char*>(data.data() + offset), 4);
        for (char c : name) {
            if (uint8_t(c) < 0x20 || uint8_t(c) > 0x7e) bail(ipa::fmt("invalid DMAP tag at byte {}", offset));
        }
        size_t length = be32(data.data() + offset + 4);
        size_t remaining = data.size() - offset - 8;
        if (length > remaining) {
            bail(ipa::fmt("DMAP tag {} length {} exceeds remaining response length {}", name, length, remaining));
        }
        size_t end = offset + 8 + length;
        BytesView payload = data.subspan(offset + 8, length);
        visit(name, payload);
        if (is_container(name)) walk_at_depth(payload, depth + 1, visit);
        offset = end;
    }
}

}  // namespace

Bytes tag(std::string_view name, BytesView payload) {
    if (payload.size() > UINT32_MAX) bail("out of range integral type conversion attempted");
    Bytes bytes;
    bytes.reserve(8 + payload.size());
    append(bytes, name.substr(0, 4));
    put_be32(bytes, uint32_t(payload.size()));
    append(bytes, payload);
    return bytes;
}

Bytes uint8(std::string_view name, uint8_t value) {
    uint8_t byte = value;
    return tag(name, BytesView(&byte, 1));
}

Bytes uint32(std::string_view name, uint32_t value) {
    uint8_t bytes[4];
    store_be32(bytes, value);
    return tag(name, BytesView(bytes, 4));
}

Bytes string(std::string_view name, std::string_view value) { return tag(name, view(value)); }

void walk(BytesView data, const Visitor& visit) { walk_at_depth(data, 0, visit); }

std::optional<uint64_t> first_uint(BytesView data, std::string_view target) {
    std::optional<uint64_t> result;
    walk(data, [&](std::string_view name, BytesView payload) {
        if (result || name != target) return;
        if (payload.size() == 4) {
            result = be32(payload.data());
        } else if (payload.size() == 8) {
            result = be64(payload.data());
        } else {
            bail(ipa::fmt("tag {} has invalid integer length {}", target, payload.size()));
        }
    });
    return result;
}

}  // namespace ipa::store::dmap
