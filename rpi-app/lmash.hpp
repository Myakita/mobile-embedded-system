#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// LMash v1 frame (protocol/spec/lmash-v1.md): 54 bytes, little-endian. Only the header fields edge
// needs to route a frame are read here; the payload is forwarded untouched.
constexpr std::size_t LMASH_V1_SIZE = 54;

// After lmash_topic validates the frame, select the transport QoS: 1 for a COMMAND and for a TELEMETRY
// with the ACK flag (0x40, a delivery confirmation must not be lost), 0 for other telemetry.
int lmash_qos(const uint8_t* frame);

// The three receive checks of the spec in their order (length, version, messageType); `error` says
// which one failed.
bool lmash_check(const uint8_t* frame, std::size_t size, std::string& error);

bool lmash_is_command(const uint8_t* frame);

// destinationId (offset 29), the recipient of a COMMAND.
uint64_t lmash_destination(const uint8_t* frame);

// deviceSerial (offset 13), the sender of the frame.
uint64_t lmash_source(const uint8_t* frame);

// sequence (offset 5, 4 bytes little-endian); together with lmash_source it identifies a message for dedup.
uint32_t lmash_sequence(const uint8_t* frame);

// MQTT topic for one frame, the same scheme as the Android app's MqttTopicBuilder:
//   <root>/<telemetry|command>/to/<destinationId %016X>/from/<deviceSerial %016X>
// Rejects a frame of the wrong size, a version other than 1 or an unknown messageType; `error`
// says which, and `topic` is left untouched.
bool lmash_topic(
    const std::string& root, const uint8_t* frame, std::size_t size, std::string& topic, std::string& error);
