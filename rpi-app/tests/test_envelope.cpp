// AEAD envelope (protocol/spec/envelope-v1.md): every record of protocol/vectors/envelope/aead-v1.json
// (flag 0x01, empty AAD) and aead-aad-v1.json (flag 0x03, AAD = header + topic tail) opened and, for the
// good ones, rebuilt byte for byte; then the cases the vectors cannot hold: random IVs, damaged headers,
// foreign flags and the shape of the topic tail. Pure functions, no broker.
#include "../envelope.hpp"
#include "test_util.hpp"
#include "ut.hpp"

#include <set>
#include <string>
#include <vector>

namespace
{
using testutil::from_hex;
using testutil::text;
using testutil::to_hex;

const char* const TAIL = "command/to/000000007A831204/from/00000000000003E9";
const char* const AES128_KEY = "000102030405060708090a0b0c0d0e0f";

EnvelopeKey key_of(uint64_t id, EnvelopeProfile profile, const std::string& hex)
{
    EnvelopeKey key;
    key.id = id;
    key.profile = profile;
    key.key = from_hex(hex);
    return key;
}

std::vector<uint8_t> sealed_with_aad_flag(const EnvelopeKey& key)
{
    const std::vector<uint8_t> plain(54, 0x11);
    std::vector<uint8_t> envelope;
    CHECK(envelope_seal_random(key, plain.data(), plain.size(), TAIL, envelope));
    return envelope;
}

EnvelopeStatus
open_with(const EnvelopeKey& key, const std::vector<uint8_t>& envelope, const std::string& tail)
{
    std::vector<uint8_t> plain;
    const std::vector<EnvelopeKey> keys(1, key);
    return envelope_open(keys, envelope.data(), envelope.size(), tail, plain);
}

// Status of one vector record: its profile may be one edge does not know (AES-128-CBC).
EnvelopeStatus open_record(json_object* item, std::vector<uint8_t>& plain)
{
    EnvelopeProfile profile = EnvelopeProfile::Aes128Gcm;
    if (!envelope_parse_profile(text(item, "profile"), profile))
    {
        return EnvelopeStatus::UnsupportedCrypto;
    }
    const uint64_t id = static_cast<uint64_t>(testutil::number(item, "keyId"));
    const std::vector<EnvelopeKey> keys(1, key_of(id, profile, text(item, "keyHex")));
    const auto envelope = from_hex(text(item, "envelopeHex"));
    return envelope_open(keys, envelope.data(), envelope.size(), text(item, "topicTail"), plain);
}

// A good record must also be reproducible: same key, flag and IV give the same envelope.
void check_rebuild(json_object* item, const std::vector<uint8_t>& plain)
{
    EnvelopeProfile profile = EnvelopeProfile::Aes128Gcm;
    CHECK(envelope_parse_profile(text(item, "profile"), profile));
    const auto envelope = from_hex(text(item, "envelopeHex"));
    const uint64_t id = static_cast<uint64_t>(testutil::number(item, "keyId"));
    const EnvelopeKey key = key_of(id, profile, text(item, "keyHex"));
    std::vector<uint8_t> rebuilt;
    CHECK(envelope_seal(key,
                        envelope[0],
                        envelope.data() + ENVELOPE_PREFIX_SIZE,
                        plain.data(),
                        plain.size(),
                        text(item, "topicTail"),
                        rebuilt));
    CHECK_EQ(to_hex(rebuilt), text(item, "envelopeHex"));
}

void check_file(const char* relative)
{
    json_object* root = testutil::load_vectors(relative);
    CHECK(root != nullptr);
    if (root == nullptr)
    {
        return;
    }
    CHECK(json_object_array_length(root) >= 7);
    for (std::size_t i = 0; i < json_object_array_length(root); ++i)
    {
        json_object* item = json_object_array_get_idx(root, i);
        const int before = ut::failures();
        std::vector<uint8_t> plain;
        const EnvelopeStatus status = open_record(item, plain);
        if (testutil::has(item, "error"))
        {
            CHECK_EQ(std::string(envelope_status_name(status)), text(item, "error"));
            CHECK(plain.empty());
        }
        else
        {
            CHECK_EQ(std::string(envelope_status_name(status)), std::string("OK"));
            CHECK_EQ(to_hex(plain), text(item, "plaintextHex"));
            check_rebuild(item, plain);
        }
        if (ut::failures() != before)
        {
            std::fprintf(stderr, "  in vector %s of %s\n", text(item, "name").c_str(), relative);
        }
    }
    json_object_put(root);
}

void vectors_empty_aad() { check_file("envelope/aead-v1.json"); }
void vectors_topic_aad() { check_file("envelope/aead-aad-v1.json"); }

// The same key and plaintext under the three profiles: a fresh IV every time, 92 bytes, flag 0x03.
void random_seal_round_trip()
{
    const std::vector<uint8_t> plain(54, 0x5A);
    const EnvelopeKey keys[] = {
        key_of(1, EnvelopeProfile::Aes128Gcm, AES128_KEY),
        key_of(0x0102030405060708ull, EnvelopeProfile::Aes256Gcm, std::string(AES128_KEY) + AES128_KEY),
        key_of(3, EnvelopeProfile::ChaCha20Poly1305, std::string(AES128_KEY) + AES128_KEY)};
    for (const EnvelopeKey& key : keys)
    {
        std::vector<uint8_t> first;
        std::vector<uint8_t> second;
        CHECK(envelope_seal_random(key, plain.data(), plain.size(), TAIL, first));
        CHECK(envelope_seal_random(key, plain.data(), plain.size(), TAIL, second));
        CHECK_EQ(first.size(), ENVELOPE_LMASH_SIZE);
        CHECK_EQ(int(first[0]), 3);
        CHECK_EQ(int(first[9]), 12);
        CHECK(first != second);
        const std::vector<uint8_t> iv_first(first.begin() + 10, first.begin() + 22);
        const std::vector<uint8_t> iv_second(second.begin() + 10, second.begin() + 22);
        CHECK(iv_first != iv_second);
        CHECK(open_with(key, first, TAIL) == EnvelopeStatus::Ok);
        CHECK(open_with(key, second, TAIL) == EnvelopeStatus::Ok);
        // keyId travels little-endian in bytes 1..8
        uint64_t id = 0;
        for (int i = 7; i >= 0; --i)
        {
            id = (id << 8) | first[1 + i];
        }
        CHECK(id == key.id);
    }
}

void seal_rejects_what_it_cannot_build()
{
    const std::vector<uint8_t> plain(54, 1);
    const uint8_t iv[12] = {};
    std::vector<uint8_t> out(5, 9);
    const EnvelopeKey short_key = key_of(1, EnvelopeProfile::Aes128Gcm, "00");
    CHECK(!envelope_seal(short_key, 3, iv, plain.data(), plain.size(), TAIL, out));
    CHECK(out.empty());
    const EnvelopeKey good = key_of(1, EnvelopeProfile::Aes128Gcm, AES128_KEY);
    CHECK(!envelope_seal(good, 2, iv, plain.data(), plain.size(), TAIL, out));
    CHECK(!envelope_seal(good, 0, iv, plain.data(), plain.size(), TAIL, out));
    CHECK(!envelope_seal(good, 3, nullptr, plain.data(), plain.size(), TAIL, out));
    // AES-256 needs 32 bytes, AES-128's 16 are not enough
    const EnvelopeKey half_key = key_of(1, EnvelopeProfile::Aes256Gcm, AES128_KEY);
    CHECK(!envelope_seal(half_key, 3, iv, plain.data(), plain.size(), TAIL, out));
}

void damage_in_every_region_is_caught()
{
    const EnvelopeKey key = key_of(1, EnvelopeProfile::Aes128Gcm, AES128_KEY);
    const std::vector<uint8_t> good = sealed_with_aad_flag(key);
    CHECK(open_with(key, good, TAIL) == EnvelopeStatus::Ok);
    // IV (10..21), ciphertext (22..75) and tag (76..91): the tag no longer matches
    for (const std::size_t at : {10u, 21u, 22u, 75u, 76u, 91u})
    {
        std::vector<uint8_t> bad = good;
        bad[at] ^= 0x01;
        CHECK(open_with(key, bad, TAIL) == EnvelopeStatus::AuthenticationFailed);
    }
    // ivLength is not 12
    std::vector<uint8_t> bad = good;
    bad[9] = 16;
    CHECK(open_with(key, bad, TAIL) == EnvelopeStatus::DecryptionFailed);
    // keyId of nobody
    bad = good;
    bad[1] ^= 0x01;
    CHECK(open_with(key, bad, TAIL) == EnvelopeStatus::UnknownKey);
    // fewer than 16 bytes after the IV
    bad.assign(good.begin(), good.begin() + 22 + 15);
    CHECK(open_with(key, bad, TAIL) == EnvelopeStatus::DecryptionFailed);
}

void flag_other_than_one_or_three_is_refused()
{
    const EnvelopeKey key = key_of(1, EnvelopeProfile::Aes128Gcm, AES128_KEY);
    std::vector<uint8_t> envelope = sealed_with_aad_flag(key);
    for (const int flag : {0, 2, 5, 7, 0x80, 0xFF})
    {
        envelope[0] = static_cast<uint8_t>(flag);
        CHECK(open_with(key, envelope, TAIL) == EnvelopeStatus::DecryptionFailed);
    }
    std::vector<uint8_t> out;
    const std::vector<EnvelopeKey> keys(1, key);
    const uint8_t nine[9] = {3, 1, 0, 0, 0, 0, 0, 0, 0};
    CHECK(envelope_open(keys, nine, sizeof nine, TAIL, out) == EnvelopeStatus::DecryptionFailed);
    CHECK(envelope_open(keys, nullptr, 0, TAIL, out) == EnvelopeStatus::DecryptionFailed);
}

void tail_binds_the_envelope_only_for_flag_three()
{
    const EnvelopeKey key = key_of(1, EnvelopeProfile::Aes128Gcm, AES128_KEY);
    const std::vector<uint8_t> bound = sealed_with_aad_flag(key);
    CHECK(open_with(key, bound, "command/to/000000007A831204/from/00000000000003EA") ==
          EnvelopeStatus::AuthenticationFailed);
    CHECK(open_with(key, bound, "") == EnvelopeStatus::AuthenticationFailed);
    const std::vector<uint8_t> plain(54, 0x11);
    std::vector<uint8_t> unbound;
    const uint8_t iv[12] = {1, 2, 3};
    CHECK(envelope_seal(key, 1, iv, plain.data(), plain.size(), TAIL, unbound));
    // flag 0x01 ignores the tail: the same envelope opens under any topic
    CHECK(open_with(key, unbound, "telemetry/to/0000000000000001/from/0000000000000002") ==
          EnvelopeStatus::Ok);
    CHECK(open_with(key, unbound, "") == EnvelopeStatus::Ok);
}

void topic_tail_is_the_last_five_levels()
{
    CHECK_EQ(envelope_topic_tail(std::string("mesh-a/7F10/21A0/") + TAIL), std::string(TAIL));
    CHECK_EQ(envelope_topic_tail(TAIL), std::string(TAIL));
    CHECK_EQ(envelope_topic_tail("a/b/c/telemetry/to/1/from/2"), std::string("telemetry/to/1/from/2"));
    CHECK_EQ(envelope_topic_tail("x/telemetry/to/1/from/2"), std::string("telemetry/to/1/from/2"));
}

void topic_tail_refuses_other_shapes()
{
    const char* const bad[] = {"",
                               "command",
                               "to/1/from/2",
                               "command/to/1/from",
                               "command/at/1/from/2",
                               "command/to/1/by/2",
                               "command/to//from/2",
                               "command/to/1/from/",
                               "/to/1/from/2"};
    for (const char* topic : bad)
    {
        CHECK_EQ(envelope_topic_tail(topic), std::string());
    }
}

void profile_names_and_key_sizes()
{
    EnvelopeProfile profile = EnvelopeProfile::Aes128Gcm;
    CHECK(envelope_parse_profile("AES-256-GCM", profile) && profile == EnvelopeProfile::Aes256Gcm);
    CHECK(envelope_parse_profile("ChaCha20-Poly1305", profile));
    CHECK(profile == EnvelopeProfile::ChaCha20Poly1305);
    CHECK(envelope_parse_profile("AES-128-GCM", profile) && profile == EnvelopeProfile::Aes128Gcm);
    for (const char* name : {"", "aes-128-gcm", "AES-128-CBC", "AES-192-GCM", "ChaCha20"})
    {
        CHECK(!envelope_parse_profile(name, profile));
    }
    CHECK_EQ(envelope_key_size(EnvelopeProfile::Aes128Gcm), std::size_t(16));
    CHECK_EQ(envelope_key_size(EnvelopeProfile::Aes256Gcm), std::size_t(32));
    CHECK_EQ(envelope_key_size(EnvelopeProfile::ChaCha20Poly1305), std::size_t(32));
    std::set<std::string> names;
    for (const auto status : {EnvelopeStatus::Ok,
                              EnvelopeStatus::UnknownKey,
                              EnvelopeStatus::UnsupportedCrypto,
                              EnvelopeStatus::DecryptionFailed,
                              EnvelopeStatus::AuthenticationFailed})
    {
        names.insert(envelope_status_name(status));
    }
    CHECK_EQ(names.size(), std::size_t(5));
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"vectors_empty_aad", vectors_empty_aad},
        {"vectors_topic_aad", vectors_topic_aad},
        {"random_seal_round_trip", random_seal_round_trip},
        {"seal_rejects_what_it_cannot_build", seal_rejects_what_it_cannot_build},
        {"damage_in_every_region_is_caught", damage_in_every_region_is_caught},
        {"flag_other_than_one_or_three_is_refused", flag_other_than_one_or_three_is_refused},
        {"tail_binds_the_envelope_only_for_flag_three", tail_binds_the_envelope_only_for_flag_three},
        {"topic_tail_is_the_last_five_levels", topic_tail_is_the_last_five_levels},
        {"topic_tail_refuses_other_shapes", topic_tail_refuses_other_shapes},
        {"profile_names_and_key_sizes", profile_names_and_key_sizes},
    };
    return ut::run(cases);
}
