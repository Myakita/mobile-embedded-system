#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "broker_config.hpp"
#include "lmash.hpp"

// What edge does to a frame between the UART and the broker: opening commands that come down and
// sealing what goes up. Pure functions of the config, the topic and the bytes, so they are tested
// without a broker. The rules are in protocol/spec/envelope-v1.md and lmash-v1.md.

// Outcome of accept_command. On `ok` the frame is a validated 54-byte COMMAND addressed to this device;
// otherwise `reason` is one of "bad key", "bad tag", "plaintext not allowed", "bad frame",
// "wrong destination serial" (the text edge prints after "edge: dropped command: ").
struct AcceptedCommand
{
    bool ok {false};
    std::array<uint8_t, LMASH_V1_SIZE> frame {};
    std::string reason;
};

// `topic` is the topic the message arrived on, `data` its payload. A 54-byte payload is accepted only
// when config.keys is empty; an envelope (flag 0x01 or 0x03, longer than 54 bytes) is opened with the
// keys, the AAD of a 0x03 envelope taking the tail of `topic`. Then the LMash checks (length, version,
// messageType == COMMAND), the topic must be command/to/<config.serial>/from/<id>, and the frame's
// destinationId must be config.serial.
AcceptedCommand
accept_command(const BrokerConfig& config, const std::string& topic, const uint8_t* data, std::size_t size);

// The payload to publish on `topic` for one validated LMash frame: the frame itself without keys,
// otherwise an envelope under the first key (flag 0x03, random IV, AAD = header + tail of `topic`).
// False when sealing fails or `topic` has no tail.
bool protect_frame(const BrokerConfig& config,
                   const std::string& topic,
                   const uint8_t* frame,
                   std::vector<uint8_t>& payload);
