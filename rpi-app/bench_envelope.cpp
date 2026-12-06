#include "bench_envelope.hpp"

#include <json-c/json.h>
#include <openssl/evp.h>

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace
{
using Bytes = std::vector<unsigned char>;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

constexpr std::size_t HeaderSize = 10;
constexpr std::size_t NonceSize = 12;
constexpr std::size_t TagSize = 16;

std::optional<Bytes> decode_hex(std::string_view input)
{
    if (input.size() % 2 != 0 || input.size() > 4096)
    {
        return std::nullopt;
    }
    Bytes result(input.size() / 2);
    for (std::size_t index = 0; index < result.size(); ++index)
    {
        const auto* begin = input.data() + index * 2;
        unsigned char value = 0;
        const auto parsed = std::from_chars(begin, begin + 2, value, 16);
        if (parsed.ec != std::errc {} || parsed.ptr != begin + 2)
        {
            return std::nullopt;
        }
        result[index] = value;
    }
    return result;
}

const EVP_CIPHER* cipher_for(std::string_view profile)
{
    if (profile == "AES-128-GCM")
        return EVP_aes_128_gcm();
    if (profile == "AES-256-GCM")
        return EVP_aes_256_gcm();
    if (profile == "ChaCha20-Poly1305")
        return EVP_chacha20_poly1305();
    return nullptr;
}

std::optional<Bytes> decrypt(const EVP_CIPHER* cipher, const Bytes& key, const Bytes& envelope)
{
    if (cipher == nullptr || key.size() != static_cast<std::size_t>(EVP_CIPHER_key_length(cipher)) ||
        envelope.size() < HeaderSize + NonceSize + TagSize || envelope[0] != 1 || envelope[9] != NonceSize)
    {
        return std::nullopt;
    }
    const auto body_size = envelope.size() - HeaderSize - NonceSize - TagSize;
    if (body_size > std::numeric_limits<int>::max())
    {
        return std::nullopt;
    }
    const auto* nonce = envelope.data() + HeaderSize;
    const auto* body = nonce + NonceSize;
    std::array<unsigned char, TagSize> tag {};
    for (std::size_t i = 0; i < TagSize; ++i)
    {
        tag[i] = body[body_size + i];
    }
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),
                                                                        EVP_CIPHER_CTX_free);
    Bytes plaintext(body_size + EVP_MAX_BLOCK_LENGTH);
    int decoded = 0;
    int final = 0;
    if (!ctx || EVP_DecryptInit_ex(ctx.get(), cipher, nullptr, key.data(), nonce) != 1 ||
        EVP_DecryptUpdate(ctx.get(), plaintext.data(), &decoded, body, static_cast<int>(body_size)) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_TAG, TagSize, tag.data()) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), plaintext.data() + decoded, &final) != 1)
    {
        return std::nullopt;
    }
    plaintext.resize(static_cast<std::size_t>(decoded + final));
    return plaintext;
}

std::string_view field(json_object* item, const char* name)
{
    json_object* value = nullptr;
    if (json_object_object_get_ex(item, name, &value) && json_object_is_type(value, json_type_string))
    {
        return {json_object_get_string(value), static_cast<std::size_t>(json_object_get_string_len(value))};
    }
    return {};
}

// Запись без keyId проходит проверку; с keyId байты 1..8 конверта (little-endian) должны совпасть.
bool key_id_matches(json_object* item, const Bytes& envelope)
{
    json_object* value = nullptr;
    if (!json_object_object_get_ex(item, "keyId", &value))
    {
        return true;
    }
    if (envelope.size() < 9)
    {
        return false;
    }
    std::uint64_t key_id = 0;
    for (std::size_t index = 0; index < 8; ++index)
    {
        key_id |= static_cast<std::uint64_t>(envelope[1 + index]) << (8 * index);
    }
    return key_id == static_cast<std::uint64_t>(json_object_get_int64(value));
}

// Отклонение по классу из поля error. plaintextHex не читается.
bool rejected_as(json_object* item, std::string_view error)
{
    const auto key = decode_hex(field(item, "keyHex"));
    const auto envelope = decode_hex(field(item, "envelopeHex"));
    if (!key || !envelope)
    {
        return false;
    }
    const auto* cipher = cipher_for(field(item, "profile"));
    bool rejected = false;
    if (error == "UNSUPPORTED_CRYPTO")
    {
        rejected = cipher == nullptr;
    }
    else if (error == "UNKNOWN_KEY")
    {
        rejected = cipher != nullptr && !key_id_matches(item, *envelope);
    }
    else if (error == "DECRYPTION_FAILED" || error == "AUTHENTICATION_FAILED")
    {
        rejected = cipher != nullptr && key_id_matches(item, *envelope) && !decrypt(cipher, *key, *envelope);
    }
    if (rejected)
    {
        const auto name = field(item, "name");
        std::printf("PASS %.*s: rejected (%.*s)\n",
                    static_cast<int>(name.size()),
                    name.data(),
                    static_cast<int>(error.size()),
                    error.data());
    }
    return rejected;
}

bool verify_vector(json_object* item)
{
    const auto error = field(item, "error");
    if (!error.empty())
    {
        return rejected_as(item, error);
    }
    const auto profile = field(item, "profile");
    auto key = decode_hex(field(item, "keyHex"));
    auto envelope = decode_hex(field(item, "envelopeHex"));
    const auto expected = decode_hex(field(item, "plaintextHex"));
    const auto* cipher = cipher_for(profile);
    if (!cipher || !key || !envelope || !expected || expected->empty() || !key_id_matches(item, *envelope) ||
        decrypt(cipher, *key, *envelope) != expected)
    {
        return false;
    }
    key->front() ^= 1;
    if (decrypt(cipher, *key, *envelope))
    {
        return false;
    }
    key->front() ^= 1;
    envelope->back() ^= 1;
    if (decrypt(cipher, *key, *envelope))
    {
        return false;
    }
    std::printf("PASS %.*s: shared vector, wrong key and modified tag\n",
                static_cast<int>(profile.size()),
                profile.data());
    return true;
}
} // namespace

int verify_bench_envelopes(const char* fixture_path)
{
    Json vectors(json_object_from_file(fixture_path), json_object_put);
    if (!vectors || !json_object_is_type(vectors.get(), json_type_array) ||
        json_object_array_length(vectors.get()) == 0)
    {
        std::fprintf(stderr, "edge bench: invalid vector fixture\n");
        return 1;
    }
    for (std::size_t index = 0; index < json_object_array_length(vectors.get()); ++index)
    {
        if (!verify_vector(json_object_array_get_idx(vectors.get(), index)))
        {
            std::fprintf(stderr, "edge bench: vector %zu failed\n", index);
            return 1;
        }
    }
    return 0;
}
