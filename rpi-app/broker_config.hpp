#pragma once

#include <cstdint>
#include <istream>
#include <set>
#include <string>
#include <vector>

#include "envelope.hpp"

// How many `key=` lines edge accepts; the first one seals what it publishes, all of them open commands.
constexpr std::size_t MAX_ENVELOPE_KEYS = 8;

// How many `admin=` lines edge accepts.
constexpr std::size_t MAX_ADMINS = 8;

// How many `path=` lines edge accepts.
constexpr std::size_t MAX_PATHS = 4;

// One extra broker from `path=<name>:<host>:<port>`.
struct BrokerPath
{
    std::string name;
    std::string host;
    uint16_t port {0};
};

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
    // Devices allowed to send this device a config message (K-4, protocol/spec/config-v1.md): `admin=<16
    // hex>`, repeatable, stored upper-case. Empty: every config message is answered DENIED.
    std::vector<std::string> admins;
    // Where the applied config version and the config are kept (`state=<path>`). Empty: kept in memory only.
    std::string state_path;
    // Extra brokers (`path=<name>:<host>:<port>`, repeatable, file order, at most MAX_PATHS). Empty: none.
    std::vector<BrokerPath> paths;
    // Direct link (`direct=<address>:<port>`, at most one). Empty host: off. Needs serial= and a key=.
    std::string direct_host;
    uint16_t direct_port {0};
};

// One "key=value" per line; blank lines and lines starting with '#' are skipped, the value is
// everything after the first '='. host, cafile and topic_root are required (the stand is always
// TLS), unknown keys are errors so a typo fails loudly instead of silently using a default.
// serial is exactly 16 hex digits; key is <decimal keyId>:<AES-128-GCM|AES-256-GCM|ChaCha20-Poly1305>:<hex>
// with 16 (AES-128) or 32 bytes of key, keyIds unique; errors never repeat the key material.
// admin is exactly 16 hex digits, at most MAX_ADMINS, no duplicates; state is a non-empty path.
// path is <name>:<host>:<port>: name is 1-16 chars of [a-z0-9], unique; host is non-empty and has no ':';
// port 1-65535; at most MAX_PATHS. direct is <address>:<port> (address before the last ':', non-empty,
// port 1-65535), at most one, and only with serial= and at least one key=. Errors never repeat the value.
bool parse_broker_config(std::istream& in, BrokerConfig& config, std::string& error);

bool load_broker_config(const std::string& path, BrokerConfig& config, std::string& error);

// One filter per prefix of topic_root, shortest first: "mesh-a/7F10/21A0" gives
// mesh-a/command/to/<serial>/from/+, mesh-a/7F10/command/..., mesh-a/7F10/21A0/command/...
std::vector<std::string> command_subscriptions(const std::string& topic_root, const std::string& serial);

// The same for any message kind: "<prefix>/<kind>/to/<serial>/from/+" for every prefix of topic_root.
// command_subscriptions is kind "command"; config_subscriptions (config_msg.hpp) is kind "config".
std::vector<std::string>
message_subscriptions(const std::string& topic_root, const std::string& kind, const std::string& serial);
