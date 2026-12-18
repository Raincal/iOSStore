// Tests for core/der: TLV parsing, canonical-encoding enforcement, scalar
// decoders, and an X.509 walk modelled on fairplay_scinfo.rs (certificate
// chain generated with OpenSSL: CA + leaf signed with sha1WithRSAEncryption).
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/crypto.h"
#include "core/der.h"
#include "core/error.h"
#include "tests/test.h"

using namespace ipa;

namespace {

Bytes hx(std::string_view text) {
    std::string clean;
    for (char c : text)
        if (!std::isspace(static_cast<unsigned char>(c))) clean += c;
    return from_hex(clean);
}

Bytes read_binary(const std::string& relative) {
    std::ifstream in(test::data_path(relative), std::ios::binary);
    if (!in) throw ipa::Error("cannot open fixture " + relative);
    std::ostringstream out;
    out << in.rdbuf();
    return to_bytes(out.str());
}

std::string hex(BytesView bytes) { return hex_lower(bytes); }

// Name ::= SEQUENCE OF SET OF AttributeTypeAndValue -> (CN, O, OU) lists.
struct Names {
    std::vector<std::string> common, organization, unit;
};

Names parse_name(const der::Element& name) {
    Names out;
    der::Reader rdns(name.value);
    while (!rdns.empty()) {
        der::Reader set(rdns.expect(der::kSet).value);
        while (!set.empty()) {
            der::Reader attribute(set.expect(der::kSequence).value);
            std::string oid = der::oid_to_string(attribute.expect(der::kOid).value);
            der::Element value = attribute.next();
            attribute.finish();
            CHECK(value.tag == der::kPrintableString || value.tag == der::kUtf8String || value.tag == der::kIa5String);
            std::string text = to_string(value.value);
            if (oid == "2.5.4.3") out.common.push_back(text);
            if (oid == "2.5.4.10") out.organization.push_back(text);
            if (oid == "2.5.4.11") out.unit.push_back(text);
        }
    }
    return out;
}

struct Certificate {
    der::Element tbs, signature_algorithm;
    std::string signature_oid;
    BytesView signature;
    der::Element tbs_signature_algorithm, issuer, subject;
    BytesView modulus, exponent;
    bool has_basic_constraints = false;
    bool is_ca = false;
};

Certificate parse_certificate(BytesView der_bytes) {
    Certificate cert;
    der::Reader top(der_bytes);
    der::Reader certificate(top.expect(der::kSequence).value);
    top.finish();
    cert.tbs = certificate.expect(der::kSequence);
    cert.signature_algorithm = certificate.expect(der::kSequence);
    cert.signature = der::bit_string(certificate.expect(der::kBitString));
    certificate.finish();
    {
        der::Reader alg(cert.signature_algorithm.value);
        cert.signature_oid = der::oid_to_string(alg.expect(der::kOid).value);
        alg.optional(der::kNull);
        alg.finish();
    }
    der::Reader tbs(cert.tbs.value);
    if (auto version = tbs.optional(0xa0)) {
        der::Reader v(version->value);
        BytesView number = der::unsigned_integer(v.expect(der::kInteger));
        CHECK(number.size() == 1 && number[0] == 2);
        v.finish();
    }
    tbs.expect(der::kInteger);  // serial number
    cert.tbs_signature_algorithm = tbs.expect(der::kSequence);
    cert.issuer = tbs.expect(der::kSequence);
    tbs.expect(der::kSequence);  // validity
    cert.subject = tbs.expect(der::kSequence);
    der::Reader spki(tbs.expect(der::kSequence).value);
    {
        der::Reader alg(spki.expect(der::kSequence).value);
        CHECK_EQ(der::oid_to_string(alg.expect(der::kOid).value), std::string("1.2.840.113549.1.1.1"));
        CHECK(alg.expect(der::kNull).value.empty());
        alg.finish();
        BytesView key_bits = der::bit_string(spki.expect(der::kBitString));
        spki.finish();
        der::Reader outer(key_bits);
        der::Reader rsa(outer.expect(der::kSequence).value);
        outer.finish();
        cert.modulus = der::unsigned_integer(rsa.expect(der::kInteger));
        cert.exponent = der::unsigned_integer(rsa.expect(der::kInteger));
        rsa.finish();
    }
    tbs.optional(0x81);  // issuerUniqueID
    tbs.optional(0x82);  // subjectUniqueID
    if (auto extensions = tbs.optional(0xa3)) {
        der::Reader wrapper(extensions->value);
        der::Reader list(wrapper.expect(der::kSequence).value);
        wrapper.finish();
        while (!list.empty()) {
            der::Reader extension(list.expect(der::kSequence).value);
            std::string oid = der::oid_to_string(extension.expect(der::kOid).value);
            extension.optional(der::kBoolean);  // critical
            BytesView value = extension.expect(der::kOctetString).value;
            extension.finish();
            if (oid == "2.5.29.19") {
                cert.has_basic_constraints = true;
                der::Reader outer(value);
                der::Reader constraints(outer.expect(der::kSequence).value);
                outer.finish();
                if (auto ca = constraints.optional(der::kBoolean)) cert.is_ca = ca->value.size() == 1 && ca->value[0] == 0xff;
                constraints.optional(der::kInteger);
                constraints.finish();
            }
        }
    }
    tbs.finish();
    return cert;
}

}  // namespace

TEST(der_reader_walks_nested_values) {
    // SEQUENCE { INTEGER 5, [0] { OCTET STRING "ab" }, [1] primitive 01, NULL }
    Bytes data = hx("300e 020105 a004 04026162 810101 0500");
    der::Reader top(data);
    der::Element sequence = top.expect(der::kSequence);
    top.finish();
    CHECK(sequence.constructed());
    CHECK_EQ(sequence.encoded.size(), data.size());
    der::Reader reader(sequence.value);
    CHECK(reader.peek()->tag == der::kInteger);
    CHECK(reader.peek()->tag == der::kInteger);  // peek does not advance
    CHECK(!reader.optional(der::kOctetString));  // mismatch leaves the reader in place
    CHECK_EQ(hex(der::unsigned_integer(reader.expect(der::kInteger))), std::string("05"));
    der::Element context = reader.next();
    CHECK_EQ(context.context_number(), 0);
    CHECK(context.constructed());
    CHECK_EQ(hex(context.encoded), std::string("a00404026162"));
    der::Reader inner(context.value);
    CHECK_EQ(to_string(inner.expect(der::kOctetString).value), std::string("ab"));
    inner.finish();
    auto implicit = reader.optional(0x81);
    CHECK(implicit.has_value());
    CHECK_EQ(implicit->context_number(), 1);
    CHECK(!implicit->constructed());
    CHECK_THROWS(reader.expect(der::kInteger));
    CHECK(reader.expect(der::kNull).value.empty());
    CHECK(reader.empty());
    CHECK(!reader.peek().has_value());
    CHECK(!reader.optional(der::kNull).has_value());
    CHECK_THROWS(reader.next());
    reader.finish();
    Bytes octets = hx("0400");
    der::Reader universal(octets);
    CHECK_EQ(universal.next().context_number(), -1);
}

TEST(der_long_form_lengths) {
    Bytes value128(128, 0x41), value300(300, 0x42), value70000(70000, 0x43);
    Bytes a = hx("048180");
    append(a, value128);
    Bytes b = hx("0482012c");
    append(b, value300);
    Bytes c = hx("0483011170");
    append(c, value70000);
    CHECK(der::Reader(a).expect(der::kOctetString).value.size() == 128);
    CHECK(der::Reader(b).expect(der::kOctetString).value.size() == 300);
    CHECK(der::Reader(c).expect(der::kOctetString).value.size() == 70000);
}

TEST(der_rejects_malformed_and_noncanonical_encodings) {
    auto rejects = [](const char* text) {
        Bytes data = hx(text);
        der::Reader reader(data);
        CHECK_THROWS(reader.next());
        der::Reader peeker(data);
        CHECK_THROWS(peeker.peek());
    };
    rejects("3080020101 0000");    // indefinite length
    rejects("30810102 01");        // long form for a short length
    rejects("3082007f" "00");      // leading zero length byte
    rejects("0482000100");         // non-minimal 2-byte length
    rejects("3003 0201");          // value runs past the end
    rejects("30");                 // missing length
    rejects("3082 01");            // truncated length bytes
    rejects("1f2201 00");          // high tag number form
    rejects("0000");               // end-of-contents
    rejects("0485 0000000001 00"); // length field too large
    Bytes trailing = hx("0500 00");
    der::Reader reader(trailing);
    reader.expect(der::kNull);
    CHECK_THROWS(reader.finish());
}

TEST(der_oid_to_string) {
    CHECK_EQ(der::oid_to_string(hx("2a864886f70d010105")), std::string("1.2.840.113549.1.1.5"));
    CHECK_EQ(der::oid_to_string(hx("2a864886f70d010101")), std::string("1.2.840.113549.1.1.1"));
    CHECK_EQ(der::oid_to_string(hx("2a8648ce3d030107")), std::string("1.2.840.10045.3.1.7"));
    CHECK_EQ(der::oid_to_string(hx("2a8648ce3d0201")), std::string("1.2.840.10045.2.1"));
    CHECK_EQ(der::oid_to_string(hx("2b0e03021a")), std::string("1.3.14.3.2.26"));
    CHECK_EQ(der::oid_to_string(hx("551d13")), std::string("2.5.29.19"));
    CHECK_EQ(der::oid_to_string(hx("8837")), std::string("2.999"));
    CHECK_EQ(der::oid_to_string(hx("00")), std::string("0.0"));
    CHECK_EQ(der::oid_to_string(hx("27")), std::string("0.39"));
    CHECK_EQ(der::oid_to_string(hx("28")), std::string("1.0"));
    CHECK_EQ(der::oid_to_string(hx("608648016503040201")), std::string("2.16.840.1.101.3.4.2.1"));
    CHECK_THROWS(der::oid_to_string({}));
    CHECK_THROWS(der::oid_to_string(hx("2a86")));          // truncated arc
    CHECK_THROWS(der::oid_to_string(hx("2a8001")));        // non-minimal arc
    CHECK_THROWS(der::oid_to_string(hx("2affffffffffffffffff7f")));  // arc overflow
}

TEST(der_unsigned_integer_and_bit_string) {
    auto integer = [](const char* text) { return der::unsigned_integer(der::Reader(hx(text)).next()); };
    Bytes zero = hx("020100"), high = hx("02020080"), exponent = hx("0203010001");
    CHECK_EQ(hex(der::unsigned_integer(der::Reader(zero).next())), std::string("00"));
    CHECK_EQ(hex(der::unsigned_integer(der::Reader(high).next())), std::string("80"));
    CHECK_EQ(hex(der::unsigned_integer(der::Reader(exponent).next())), std::string("010001"));
    CHECK_THROWS(integer("020180"));    // negative
    CHECK_THROWS(integer("0202007f"));  // non-minimal
    CHECK_THROWS(integer("0200"));      // empty
    CHECK_THROWS(integer("0401ff"));    // not an INTEGER
    Bytes implicit = hx("810101");
    CHECK_EQ(hex(der::unsigned_integer(der::Reader(implicit).next())), std::string("01"));

    Bytes empty_bits = hx("030100"), bits = hx("030300abcd");
    CHECK(der::bit_string(der::Reader(empty_bits).next()).empty());
    CHECK_EQ(hex(der::bit_string(der::Reader(bits).next())), std::string("abcd"));
    Bytes unused = hx("03020180"), missing = hx("0300");
    CHECK_THROWS(der::bit_string(der::Reader(unused).next()));
    CHECK_THROWS(der::bit_string(der::Reader(missing).next()));
}

TEST(der_x509_chain_like_fairplay_scinfo) {
    Bytes ca_der = read_binary("core/der_test_ca.der");
    Bytes leaf_der = read_binary("core/der_test_leaf.der");
    Certificate ca = parse_certificate(ca_der);
    Certificate leaf = parse_certificate(leaf_der);

    CHECK_EQ(leaf.signature_oid, std::string("1.2.840.113549.1.1.5"));
    CHECK(equal(leaf.signature_algorithm.encoded, leaf.tbs_signature_algorithm.encoded));
    Names issuer = parse_name(leaf.issuer);
    CHECK(!issuer.common.empty());
    CHECK_EQ(issuer.common.back(), std::string("Example Test Certification Authority"));
    CHECK(issuer.organization == std::vector<std::string>{"Example Org."});
    CHECK(issuer.unit == std::vector<std::string>{"Example Certification Unit"});
    Names subject = parse_name(leaf.subject);
    CHECK(subject.common.back().rfind("SINF.", 0) == 0);
    CHECK(subject.unit == std::vector<std::string>{"Example Leaf Unit"});
    CHECK(leaf.has_basic_constraints);
    CHECK(!leaf.is_ca);
    CHECK_EQ(leaf.signature.size(), size_t(128));
    CHECK_EQ(leaf.modulus.size(), size_t(128));
    CHECK(leaf.modulus[0] & 0x80);
    CHECK_EQ(hex(leaf.exponent), std::string("010001"));

    // The CA signature over the TBS bytes (re-encoding == original DER encoding).
    CHECK(crypto::rsa_pkcs1_verify(ca.modulus, ca.exponent, "sha1", leaf.tbs.encoded, leaf.signature));
    CHECK(crypto::rsa_pkcs1_verify(ca.modulus, ca.exponent, "sha1", ca.tbs.encoded, ca.signature));
    CHECK(!crypto::rsa_pkcs1_verify(leaf.modulus, leaf.exponent, "sha1", leaf.tbs.encoded, leaf.signature));
    Bytes tampered(leaf.tbs.encoded.begin(), leaf.tbs.encoded.end());
    tampered[tampered.size() - 1] ^= 1;
    CHECK(!crypto::rsa_pkcs1_verify(ca.modulus, ca.exponent, "sha1", tampered, leaf.signature));

    // Truncations anywhere fail cleanly with ipa::Error.
    for (size_t cut = 0; cut < leaf_der.size(); cut += 7) {
        Bytes truncated(leaf_der.begin(), leaf_der.begin() + long(cut));
        CHECK_THROWS(parse_certificate(truncated));
    }
}
