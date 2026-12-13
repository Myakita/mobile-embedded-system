#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <vector>

#include "broker_config.hpp"

struct mosquitto;
struct mosquitto_message;

// One message taken off a subscription.
struct MqttMessage
{
    std::string topic;
    std::string payload;
};

// Blocking MQTT client over libmosquitto, in the style of emulator/interface: bool results and
// last_error(). libmosquitto's own thread runs the network loop and reconnects after a drop, so
// open() succeeds once and publish() fails (and is retried by the caller's next frame) while the
// broker is away.
class Mqtt
{
public:
    Mqtt() = default;
    ~Mqtt() { close(); }

    // Callbacks hold `this`; the object must not move.
    Mqtt(const Mqtt&) = delete;
    Mqtt& operator=(const Mqtt&) = delete;

    // TLS with config.cafile (server certificate and host name are verified), password login if
    // config.user is set. Returns true after the broker's CONNACK, false on a refusal or after `timeout`.
    // With a receive topic (or several) it also waits for the QoS 1 grant of every subscription.
    bool open(const BrokerConfig& config,
              std::chrono::milliseconds timeout = std::chrono::seconds(10),
              const std::string& receive_topic = {});
    bool open(const BrokerConfig& config,
              std::chrono::milliseconds timeout,
              const std::vector<std::string>& receive_topics);

    // QoS 0 completes after socket send, QoS 1 after the broker acknowledges the message.
    bool publish(const std::string& topic,
                 const uint8_t* data,
                 std::size_t size,
                 int qos,
                 std::chrono::milliseconds timeout = std::chrono::seconds(10));

    void close();

    // Payload of the next message, waiting up to `timeout` (the benchmarks' way of reading).
    std::optional<std::string> receive(std::chrono::milliseconds timeout);

    // Topic and payload of the next message without waiting; std::nullopt when there is none. Meant
    // for a poll loop: wake_fd() becomes readable when a message arrives, and the call that finds the
    // queue empty clears it again, so read until std::nullopt.
    std::optional<MqttMessage> next_message();
    int wake_fd() const noexcept { return wake_[0]; }

    bool is_open() const noexcept { return mosq_ != nullptr; }
    // True from the broker's CONNACK with code 0 until the session drops or close() is called.
    bool connected() const noexcept { return connected_; }
    const std::string& last_error() const noexcept { return last_error_; }

private:
    static void on_connect(mosquitto* mosq, void* self, int rc);
    static void on_disconnect(mosquitto*, void* self, int rc);
    static void on_publish(mosquitto* mosq, void* self, int mid);
    static void on_log(mosquitto* mosq, void* self, int level, const char* text);
    static void on_message(mosquitto*, void* self, const mosquitto_message* message);
    static void on_subscribe(mosquitto*, void* self, int mid, int count, const int* granted_qos);

    void set_callbacks();
    int start_connection(const BrokerConfig& config);

    mosquitto* mosq_ {nullptr};
    std::string last_error_;
    std::atomic<bool> connected_ {false};

    std::mutex mutex_;
    std::condition_variable changed_;
    bool connack_seen_ {false};
    int connack_rc_ {0};
    std::size_t subacks_seen_ {0};
    bool suback_ok_ {true};
    int acked_mid_ {-1};
    std::string last_log_;
    std::vector<std::string> receive_topics_;
    std::queue<MqttMessage> received_;
    int wake_[2] {-1, -1};
};
