#include "link.hpp"

#include <algorithm>
#include <cstdlib>

#include <openssl/rand.h>

namespace
{
// `reason` for a failed open: what is wrong with the key, the tag or the shape of the envelope.
const char* envelope_reason(EnvelopeStatus status)
{
    switch (status)
    {
    case EnvelopeStatus::UnknownKey:
    case EnvelopeStatus::UnsupportedCrypto:
        return "bad key";
    case EnvelopeStatus::AuthenticationFailed:
        return "bad tag";
    default:
        return "bad frame";
    }
}

// Plain 54 bytes or an envelope, into `plain`; false with `reason` set when it is neither or not allowed.
bool open_payload(const BrokerConfig& config,
                  const std::string& tail,
                  const uint8_t* data,
                  std::size_t size,
                  std::vector<uint8_t>& plain,
                  std::string& reason)
{
    if (size == LMASH_V1_SIZE)
    {
        if (!config.keys.empty())
        {
            reason = "plaintext not allowed";
            return false;
        }
        plain.assign(data, data + size);
        return true;
    }
    const bool is_envelope =
        size > LMASH_V1_SIZE && (data[0] == ENVELOPE_FLAG_PLAIN_AAD || data[0] == ENVELOPE_FLAG_TOPIC_AAD);
    if (!is_envelope)
    {
        reason = "bad frame";
        return false;
    }
    const EnvelopeStatus status = envelope_open(config.keys, data, size, tail, plain);
    if (status != EnvelopeStatus::Ok)
    {
        reason = envelope_reason(status);
        return false;
    }
    return true;
}

// "command/to/<serial>/from/<id>" is the shape of an accepted topic tail.
bool tail_is_command_for(const std::string& tail, const std::string& serial)
{
    const std::string prefix = "command/to/" + serial + "/from/";
    return tail.compare(0, prefix.size(), prefix) == 0 && tail.size() > prefix.size();
}

bool destination_is(const uint8_t* frame, const std::string& serial)
{
    return !serial.empty() && std::strtoull(serial.c_str(), nullptr, 16) == lmash_destination(frame);
}

// "" when the direct body opens to a valid command for this device, otherwise the reason.
// `plain` gets the opened 54 bytes.
std::string direct_rejection(const BrokerConfig& config,
                             const uint8_t* body,
                             std::size_t size,
                             std::vector<uint8_t>& plain)
{
    if (config.keys.empty())
    {
        return "plaintext not allowed";
    }
    if (size != ENVELOPE_LMASH_SIZE || body[0] != ENVELOPE_FLAG_PLAIN_AAD)
    {
        return "bad frame";
    }
    const EnvelopeStatus status = envelope_open(config.keys, body, size, "", plain);
    if (status != EnvelopeStatus::Ok)
    {
        return envelope_reason(status);
    }
    std::string error;
    if (!lmash_check(plain.data(), plain.size(), error) || !lmash_is_command(plain.data()))
    {
        return "bad frame";
    }
    return destination_is(plain.data(), config.serial) ? "" : "wrong destination serial";
}
} // namespace

AcceptedCommand
accept_command(const BrokerConfig& config, const std::string& topic, const uint8_t* data, std::size_t size)
{
    AcceptedCommand result;
    const std::string tail = envelope_topic_tail(topic);
    std::vector<uint8_t> plain;
    std::string error;
    if (tail.empty() || tail.rfind("command/", 0) != 0)
    {
        result.reason = "bad frame";
    }
    else if (open_payload(config, tail, data, size, plain, result.reason))
    {
        if (!lmash_check(plain.data(), plain.size(), error) || !lmash_is_command(plain.data()))
        {
            result.reason = "bad frame";
        }
        else if (!tail_is_command_for(tail, config.serial) || !destination_is(plain.data(), config.serial))
        {
            result.reason = "wrong destination serial";
        }
        else
        {
            std::copy(plain.begin(), plain.end(), result.frame.begin());
            result.ok = true;
        }
    }
    return result;
}

bool protect_frame(const BrokerConfig& config,
                   const std::string& topic,
                   const uint8_t* frame,
                   std::vector<uint8_t>& payload)
{
    if (config.keys.empty())
    {
        payload.assign(frame, frame + LMASH_V1_SIZE);
        return true;
    }
    const std::string tail = envelope_topic_tail(topic);
    return !tail.empty() && envelope_seal_random(config.keys.front(), frame, LMASH_V1_SIZE, tail, payload);
}

AcceptedCommand accept_direct_command(const BrokerConfig& config, const uint8_t* body, std::size_t size)
{
    AcceptedCommand result;
    std::vector<uint8_t> plain;
    result.reason = direct_rejection(config, body, size, plain);
    if (result.reason.empty())
    {
        std::copy(plain.begin(), plain.end(), result.frame.begin());
        result.ok = true;
    }
    return result;
}

bool protect_direct_frame(const BrokerConfig& config, const uint8_t* frame, std::vector<uint8_t>& body)
{
    if (config.keys.empty())
    {
        return false;
    }
    uint8_t iv[ENVELOPE_IV_SIZE] {};
    if (RAND_bytes(iv, sizeof iv) != 1)
    {
        return false;
    }
    return envelope_seal(config.keys.front(), ENVELOPE_FLAG_PLAIN_AAD, iv, frame, LMASH_V1_SIZE, "", body);
}
