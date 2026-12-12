#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// AEAD envelope around one LMash v1 frame (protocol/spec/envelope-v1.md):
//   flag(1) | keyId(8, LE) | ivLength(1) | iv(12) | ciphertext | tag(16)
// flag 0x01 has an empty AAD, flag 0x03 binds the topic: AAD = envelope bytes 0..9 || topic tail
// ("<message_type>/to/<DEST16>/from/<SRC16>", the last five levels of the real topic).
constexpr uint8_t ENVELOPE_FLAG_PLAIN_AAD = 0x01;
constexpr uint8_t ENVELOPE_FLAG_TOPIC_AAD = 0x03;
constexpr std::size_t ENVELOPE_PREFIX_SIZE = 10;
constexpr std::size_t ENVELOPE_IV_SIZE = 12;
constexpr std::size_t ENVELOPE_TAG_SIZE = 16;
// What a sealed 54-byte LMash frame weighs on the wire.
constexpr std::size_t ENVELOPE_LMASH_SIZE = ENVELOPE_PREFIX_SIZE + ENVELOPE_IV_SIZE + 54 + ENVELOPE_TAG_SIZE;

enum class EnvelopeProfile
{
    Aes128Gcm,
    Aes256Gcm,
    ChaCha20Poly1305
};

struct EnvelopeKey
{
    uint64_t id {0};
    EnvelopeProfile profile {EnvelopeProfile::Aes128Gcm};
    std::vector<uint8_t> key;
};

// Receive-side outcome, named as the classes of the spec's "Классы ошибок".
enum class EnvelopeStatus
{
    Ok,
    UnknownKey,
    UnsupportedCrypto,
    DecryptionFailed,
    AuthenticationFailed
};

// "AES-128-GCM", "AES-256-GCM" or "ChaCha20-Poly1305".
bool envelope_parse_profile(const std::string& name, EnvelopeProfile& profile);

// 16 bytes for AES-128-GCM, 32 for the other two.
std::size_t envelope_key_size(EnvelopeProfile profile);

// Spec class name: "UNKNOWN_KEY", "AUTHENTICATION_FAILED", ... ("OK" for Ok).
const char* envelope_status_name(EnvelopeStatus status);

// The last five levels of `topic`, or "" when there are fewer or the shape is not
// <type>/to/<id>/from/<id>.
std::string envelope_topic_tail(const std::string& topic);

// Checks run in the order of the spec (flag, keyId, profile, IV and tag lengths, tag). `tail` is the
// topic tail, used only when the flag is 0x03. `plaintext` is cleared on failure.
EnvelopeStatus envelope_open(const std::vector<EnvelopeKey>& keys,
                             const uint8_t* envelope,
                             std::size_t size,
                             const std::string& tail,
                             std::vector<uint8_t>& plaintext);

// Builds an envelope of the given flag (0x01 or 0x03) with the given IV (12 bytes); false on another
// flag, a bad key length or an OpenSSL error.
bool envelope_seal(const EnvelopeKey& key,
                   uint8_t flag,
                   const uint8_t* iv,
                   const uint8_t* plaintext,
                   std::size_t size,
                   const std::string& tail,
                   std::vector<uint8_t>& envelope);

// A 0x03 envelope with a fresh random IV (RAND_bytes), what edge puts on the wire.
bool envelope_seal_random(const EnvelopeKey& key,
                          const uint8_t* plaintext,
                          std::size_t size,
                          const std::string& tail,
                          std::vector<uint8_t>& envelope);
