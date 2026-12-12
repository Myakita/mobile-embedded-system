#pragma once

#include <cstdint>
#include <istream>
#include <set>
#include <string>
#include <vector>

#include "envelope.hpp"

// How many `key=` lines edge accepts; the first one seals what it publishes, all of them open commands.
constexpr std::size_t MAX_ENVELOPE_KEYS = 8;

// Where and how edge reaches the MQTT broker. The same key=value file is generated once for the
// whole stand (emulator/stand/lib.sh), so broker parameters have a single source.
struct BrokerConfig
{
    std::string host;
    uint16_t port {8883};
    std::string user;
    std::string password;
    std::string cafile;
    // Network root and hierarchy path joined, e.g. "mesh-a/7F10/21A0" (see the app's MqttTopicBuilder).
    std::string topic_root;
    std::set<std::string> publish_topics;
    std::string client_id {"edge"};
    // This device's LMash serial, 16 upper-case hex digits. Non-empty turns command reception on:
    // edge subscribes to <prefix>/command/to/<serial>/from/+ for every prefix of topic_root.
    std::string serial;
    // Envelope keys (`key=<keyId>:<profile>:<hex>`, repeatable). Empty: frames go up as plain 54 bytes and
    // only plain 54-byte commands come down. Otherwise the first key seals what edge publishes (flag 0x03)
    // and a plain command is refused.
    std::vector<EnvelopeKey> keys;
};

// One "key=value" per line; blank lines and lines starting with '#' are skipped, the value is
// everything after the first '='. host, cafile and topic_root are required (the stand is always
// TLS), unknown keys are errors so a typo fails loudly instead of silently using a default.
// serial is exactly 16 hex digits; key is <decimal keyId>:<AES-128-GCM|AES-256-GCM|ChaCha20-Poly1305>:<hex>
// with 16 (AES-128) or 32 bytes of key, keyIds unique; errors never repeat the key material.
bool parse_broker_config(std::istream& in, BrokerConfig& config, std::string& error);

bool load_broker_config(const std::string& path, BrokerConfig& config, std::string& error);

// One filter per prefix of topic_root, shortest first: "mesh-a/7F10/21A0" gives
// mesh-a/command/to/<serial>/from/+, mesh-a/7F10/command/..., mesh-a/7F10/21A0/command/...
std::vector<std::string> command_subscriptions(const std::string& topic_root, const std::string& serial);
