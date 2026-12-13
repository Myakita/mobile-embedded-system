#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "broker_config.hpp"
#include "ip_paths.hpp"
#include "mqtt.hpp"

// One MQTT session over the paths of K-8 (protocol/spec/ip-paths-v1.md): owns the Mqtt client and the
// PathSelector. Without paths in the config it is a plain Mqtt with retries. With two or more paths it
// also moves the session to the next working path when the current one stays down for 3 s.
// tick() must be called from the edge poll loop; it prints its path events to stdout.
class BrokerLink
{
public:
    BrokerLink() = default;

    // Mqtt is not movable, and the session must not be copied.
    BrokerLink(const BrokerLink&) = delete;
    BrokerLink& operator=(const BrokerLink&) = delete;

    // Remembers config, timeout and filters. With paths, tries them in order and the first one that
    // connects becomes the current path.
    bool open(const BrokerConfig& config,
              std::chrono::milliseconds timeout,
              const std::vector<std::string>& filters);

    // After a failed open(): tick() will keep trying to open the session.
    void keep_retrying();

    bool is_open() const;
    bool publish(const std::string& topic, const uint8_t* data, std::size_t size, int qos);

    // std::nullopt when there is no message or the session is not open.
    std::optional<MqttMessage> next_message();

    // -1 when the session is not open.
    int wake_fd() const;

    const std::string& last_error() const;

    // Address of the current path, or of the last path tried.
    const std::string& host() const;
    uint16_t port() const;

    void tick(std::chrono::steady_clock::time_point now);

private:
    bool attempt(const BrokerConfig& config, std::chrono::milliseconds timeout);
    bool attempt_path(const BrokerPath& path, std::chrono::milliseconds timeout);
    const BrokerPath* find_path(const std::string& name) const;

    void tick_retry(std::chrono::steady_clock::time_point now);
    void tick_paths(std::chrono::steady_clock::time_point now);
    void fail_over();

    BrokerConfig config_;
    std::chrono::milliseconds timeout_ {0};
    std::vector<std::string> filters_;
    Mqtt mqtt_;
    std::optional<PathSelector> selector_;
    bool retrying_ {false};
    std::optional<std::chrono::steady_clock::time_point> last_attempt_;
    std::optional<std::chrono::steady_clock::time_point> down_since_;
    std::string last_error_;
    std::string host_;
    uint16_t port_ {0};
};
