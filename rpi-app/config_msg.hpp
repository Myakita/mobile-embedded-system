#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The device configuration message (contract K-4): a JSON request that changes the device's config and a
// JSON reply. Rules, topics and error classes are in protocol/spec/config-v1.md; emulator/config_v1.py is the
// reference model and protocol/vectors/config/config-v1.json the vectors (`edge --bench-config` runs them).
// The payload is plain JSON, never sealed in an envelope.

// Requests longer than this are ignored.
constexpr std::size_t CONFIG_MAX_BYTES = 1024;

// What the device has applied: the version of the last accepted request and that request's `config` object
// as compact JSON text (empty before the first one).
struct ConfigState
{
    uint32_t applied_version {0};
    std::string config_json;
};

struct ConfigOutcome
{
    // The reply JSON (keys id, status, version, and error only for ERROR); std::nullopt: say nothing.
    std::optional<std::string> reply;
    // True when the request was applied and the state moved to a new version.
    bool changed {false};
    // For the log: "applied version 4", "rejected: DENIED", or "ignored: <why>" when there is no reply.
    std::string log;
    // The request's `from` when it is 16 upper-case hex digits (where the reply goes), else empty.
    std::string client;
};

// Called with the new version and config text once a request has passed every check; false means the
// storage failed and nothing was applied.
using ConfigSave = std::function<bool(uint32_t version, const std::string& config_json)>;

// Rules 1-7 of the spec in order, for one raw message. A storage failure (rule 3) shows only when the
// accepted config is saved, i.e. at rule 7: STORAGE_ERROR with the state unchanged. `admins` are the
// serial numbers allowed to send requests. `state` changes only when `changed` is true.
ConfigOutcome handle_config(uint64_t device_serial,
                            const std::vector<uint64_t>& admins,
                            ConfigState& state,
                            const std::string& raw,
                            const ConfigSave& save);

// 16 upper-case hex digits (the form of `to`, `from` and topic segments) to a number; false otherwise.
bool config_parse_serial(const std::string& hex, uint64_t& serial);

// For a request on "<prefix>/config/to/<device>/from/<client>" the topic of its reply,
// "<prefix>/config/to/<client>/from/<device>". Empty when request_topic has no "/config/to/" or one of
// the hex strings is empty.
std::string config_reply_topic(const std::string& request_topic,
                               const std::string& from_hex,
                               const std::string& device_hex);

// "<prefix>/config/to/<serial>/from/+" for every prefix of topic_root, as command_subscriptions does.
std::vector<std::string> config_subscriptions(const std::string& topic_root, const std::string& serial);

// The state file: `{"appliedVersion":N,"config":{...}}`. A missing file is version 0 and no error; a file
// that cannot be read or does not hold that shape is an error (state is then version 0 too).
bool load_config_state(const std::string& path, ConfigState& state, std::string& error);

// Writes path + ".tmp", flushes it to disk and renames it over `path`, so a crash leaves the old state or
// the new one. An empty config_json is written as {}.
bool save_config_state(const std::string& path, uint32_t version, const std::string& config_json);
