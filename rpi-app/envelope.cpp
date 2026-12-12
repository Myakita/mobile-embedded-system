#include "envelope.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <limits>
#include <memory>

namespace
{
constexpr std::size_t TAG_AT_OFFSET = ENVELOPE_PREFIX_SIZE + ENVELOPE_IV_SIZE;
constexpr std::size_t TOPIC_TAIL_LEVELS = 5;

const EVP_CIPHER* cipher_for(EnvelopeProfile profile)
{
    switch (profile)
    {
    case EnvelopeProfile::Aes128Gcm:
        return EVP_aes_128_gcm();
    case EnvelopeProfile::Aes256Gcm:
        return EVP_aes_256_gcm();
    case EnvelopeProfile::ChaCha20Poly1305:
        return EVP_chacha20_poly1305();
    }
    return nullptr;
}

uint64_t read_key_id(const uint8_t* envelope)
{
    uint64_t id = 0;
    for (int i = 7; i >= 0; --i)
    {
        id = (id << 8) | envelope[1 + i];
    }
    return id;
}

const EnvelopeKey* find_key(const std::vector<EnvelopeKey>& keys, uint64_t id)
{
    for (const EnvelopeKey& key : keys)
    {
        if (key.id == id)
        {
            return &key;
        }
    }
    return nullptr;
}

// flag 0x01: no AAD. flag 0x03: envelope bytes 0..9 followed by the topic tail.
std::vector<uint8_t> build_aad(const uint8_t* envelope, const std::string& tail)
{
    if (envelope[0] != ENVELOPE_FLAG_TOPIC_AAD)
    {
        return {};
    }
    std::vector<uint8_t> aad(envelope, envelope + ENVELOPE_PREFIX_SIZE);
    aad.insert(aad.end(), tail.begin(), tail.end());
    return aad;
}

// One EVP pass in either direction. `tag` is read when decrypting and written when encrypting; `in`
// and `out` hold `size` bytes.
struct AeadCall
{
    bool encrypt;
    const EVP_CIPHER* cipher;
    const std::vector<uint8_t>* key;
    const uint8_t* iv;
    const std::vector<uint8_t>* aad;
    const uint8_t* in;
    std::size_t size;
    uint8_t* out;
    uint8_t* tag;
};

bool aead_run(const AeadCall& call)
{
    if (call.size > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2))
    {
        return false;
    }
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),
                                                                        EVP_CIPHER_CTX_free);
    EVP_CIPHER_CTX* raw = ctx.get();
    const int direction = call.encrypt ? 1 : 0;
    int length = 0;
    if (!ctx || EVP_CipherInit_ex(raw, call.cipher, nullptr, call.key->data(), call.iv, direction) != 1)
    {
        return false;
    }
    const int aad_size = static_cast<int>(call.aad->size());
    if (aad_size > 0 && EVP_CipherUpdate(raw, nullptr, &length, call.aad->data(), aad_size) != 1)
    {
        return false;
    }
    if (call.size > 0 && EVP_CipherUpdate(raw, call.out, &length, call.in, static_cast<int>(call.size)) != 1)
    {
        return false;
    }
    if (!call.encrypt && EVP_CIPHER_CTX_ctrl(raw, EVP_CTRL_AEAD_SET_TAG, ENVELOPE_TAG_SIZE, call.tag) != 1)
    {
        return false;
    }
    int final_length = 0;
    if (EVP_CipherFinal_ex(raw, call.out + call.size, &final_length) != 1)
    {
        return false;
    }
    return !call.encrypt || EVP_CIPHER_CTX_ctrl(raw, EVP_CTRL_AEAD_GET_TAG, ENVELOPE_TAG_SIZE, call.tag) == 1;
}

bool key_fits(const EnvelopeKey& key) { return key.key.size() == envelope_key_size(key.profile); }
} // namespace

bool envelope_parse_profile(const std::string& name, EnvelopeProfile& profile)
{
    if (name == "AES-128-GCM")
    {
        profile = EnvelopeProfile::Aes128Gcm;
    }
    else if (name == "AES-256-GCM")
    {
        profile = EnvelopeProfile::Aes256Gcm;
    }
    else if (name == "ChaCha20-Poly1305")
    {
        profile = EnvelopeProfile::ChaCha20Poly1305;
    }
    else
    {
        return false;
    }
    return true;
}

std::size_t envelope_key_size(EnvelopeProfile profile)
{
    return profile == EnvelopeProfile::Aes128Gcm ? 16 : 32;
}

const char* envelope_status_name(EnvelopeStatus status)
{
    switch (status)
    {
    case EnvelopeStatus::Ok:
        return "OK";
    case EnvelopeStatus::UnknownKey:
        return "UNKNOWN_KEY";
    case EnvelopeStatus::UnsupportedCrypto:
        return "UNSUPPORTED_CRYPTO";
    case EnvelopeStatus::DecryptionFailed:
        return "DECRYPTION_FAILED";
    case EnvelopeStatus::AuthenticationFailed:
        return "AUTHENTICATION_FAILED";
    }
    return "DECRYPTION_FAILED";
}

std::string envelope_topic_tail(const std::string& topic)
{
    std::vector<std::string> levels;
    std::size_t begin = 0;
    for (;;)
    {
        const auto slash = topic.find('/', begin);
        levels.push_back(topic.substr(begin, slash == std::string::npos ? slash : slash - begin));
        if (slash == std::string::npos)
        {
            break;
        }
        begin = slash + 1;
    }
    const std::size_t count = levels.size();
    if (count < TOPIC_TAIL_LEVELS || levels[count - 4] != "to" || levels[count - 2] != "from")
    {
        return {};
    }
    std::string tail;
    for (std::size_t i = count - TOPIC_TAIL_LEVELS; i < count; ++i)
    {
        if (levels[i].empty())
        {
            return {};
        }
        tail += (i == count - TOPIC_TAIL_LEVELS ? "" : "/") + levels[i];
    }
    return tail;
}

EnvelopeStatus envelope_open(const std::vector<EnvelopeKey>& keys,
                             const uint8_t* envelope,
                             std::size_t size,
                             const std::string& tail,
                             std::vector<uint8_t>& plaintext)
{
    plaintext.clear();
    if (envelope == nullptr || size < ENVELOPE_PREFIX_SIZE ||
        (envelope[0] != ENVELOPE_FLAG_PLAIN_AAD && envelope[0] != ENVELOPE_FLAG_TOPIC_AAD))
    {
        return EnvelopeStatus::DecryptionFailed;
    }
    const EnvelopeKey* key = find_key(keys, read_key_id(envelope));
    if (key == nullptr)
    {
        return EnvelopeStatus::UnknownKey;
    }
    if (!key_fits(*key))
    {
        return EnvelopeStatus::UnsupportedCrypto;
    }
    if (envelope[9] != ENVELOPE_IV_SIZE || size < TAG_AT_OFFSET + ENVELOPE_TAG_SIZE)
    {
        return EnvelopeStatus::DecryptionFailed;
    }
    const std::size_t body = size - TAG_AT_OFFSET - ENVELOPE_TAG_SIZE;
    uint8_t tag[ENVELOPE_TAG_SIZE];
    std::copy(envelope + TAG_AT_OFFSET + body, envelope + size, tag);
    const std::vector<uint8_t> aad = build_aad(envelope, tail);
    plaintext.resize(body);
    const AeadCall call {false,
                         cipher_for(key->profile),
                         &key->key,
                         envelope + ENVELOPE_PREFIX_SIZE,
                         &aad,
                         envelope + TAG_AT_OFFSET,
                         body,
                         plaintext.data(),
                         tag};
    if (!aead_run(call))
    {
        plaintext.clear();
        return EnvelopeStatus::AuthenticationFailed;
    }
    return EnvelopeStatus::Ok;
}

bool envelope_seal(const EnvelopeKey& key,
                   uint8_t flag,
                   const uint8_t* iv,
                   const uint8_t* plaintext,
                   std::size_t size,
                   const std::string& tail,
                   std::vector<uint8_t>& envelope)
{
    envelope.clear();
    const bool known_flag = flag == ENVELOPE_FLAG_PLAIN_AAD || flag == ENVELOPE_FLAG_TOPIC_AAD;
    if (!known_flag || !key_fits(key) || iv == nullptr)
    {
        return false;
    }
    envelope.resize(TAG_AT_OFFSET + size + ENVELOPE_TAG_SIZE);
    envelope[0] = flag;
    for (std::size_t i = 0; i < 8; ++i)
    {
        envelope[1 + i] = static_cast<uint8_t>(key.id >> (8 * i));
    }
    envelope[9] = ENVELOPE_IV_SIZE;
    std::copy(iv, iv + ENVELOPE_IV_SIZE, envelope.begin() + ENVELOPE_PREFIX_SIZE);
    const std::vector<uint8_t> aad = build_aad(envelope.data(), tail);
    uint8_t* body = envelope.data() + TAG_AT_OFFSET;
    const AeadCall call {true,
                         cipher_for(key.profile),
                         &key.key,
                         envelope.data() + ENVELOPE_PREFIX_SIZE,
                         &aad,
                         plaintext,
                         size,
                         body,
                         body + size};
    if (!aead_run(call))
    {
        envelope.clear();
        return false;
    }
    return true;
}

bool envelope_seal_random(const EnvelopeKey& key,
                          const uint8_t* plaintext,
                          std::size_t size,
                          const std::string& tail,
                          std::vector<uint8_t>& envelope)
{
    uint8_t iv[ENVELOPE_IV_SIZE];
    if (RAND_bytes(iv, static_cast<int>(sizeof iv)) != 1)
    {
        envelope.clear();
        return false;
    }
    return envelope_seal(key, ENVELOPE_FLAG_TOPIC_AAD, iv, plaintext, size, tail, envelope);
}
