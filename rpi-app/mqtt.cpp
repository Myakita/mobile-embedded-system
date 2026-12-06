#include "mqtt.hpp"

#include <mosquitto.h>

namespace
{
void ensure_library()
{
    static const int initialised = mosquitto_lib_init();
    (void)initialised;
}

constexpr int KEEPALIVE_SECONDS = 30;
} // namespace

void Mqtt::on_connect(mosquitto* mosq, void* self, int rc)
{
    auto* mqtt = static_cast<Mqtt*>(self);
    {
        std::lock_guard<std::mutex> lock(mqtt->mutex_);
        mqtt->connack_seen_ = true;
        mqtt->connack_rc_ = rc;
    }
    if (rc == 0 && !mqtt->receive_topic_.empty() &&
        mosquitto_subscribe(mosq, nullptr, mqtt->receive_topic_.c_str(), 1) != MOSQ_ERR_SUCCESS)
    {
        on_subscribe(mosq, self, 0, 0, nullptr);
    }
    mqtt->changed_.notify_all();
}

void Mqtt::on_subscribe(mosquitto*, void* self, int, int count, const int* granted_qos)
{
    auto* mqtt = static_cast<Mqtt*>(self);
    {
        std::lock_guard<std::mutex> lock(mqtt->mutex_);
        mqtt->suback_seen_ = true;
        mqtt->suback_ok_ = count == 1 && granted_qos[0] == 1;
    }
    mqtt->changed_.notify_all();
}

void Mqtt::on_message(mosquitto*, void* self, const mosquitto_message* message)
{
    if (message->retain || message->payloadlen <= 0 || message->payloadlen > 1024)
    {
        return;
    }
    auto* mqtt = static_cast<Mqtt*>(self);
    {
        std::lock_guard<std::mutex> lock(mqtt->mutex_);
        if (mqtt->received_.size() >= 32)
        {
            return;
        }
        mqtt->received_.emplace(static_cast<const char*>(message->payload), message->payloadlen);
    }
    mqtt->changed_.notify_all();
}

std::optional<std::string> Mqtt::receive(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!changed_.wait_for(lock, timeout, [this] { return !received_.empty(); }))
    {
        return std::nullopt;
    }
    auto result = std::move(received_.front());
    received_.pop();
    return result;
}

void Mqtt::on_publish(mosquitto*, void* self, int mid)
{
    auto* mqtt = static_cast<Mqtt*>(self);
    {
        std::lock_guard<std::mutex> lock(mqtt->mutex_);
        mqtt->acked_mid_ = mid;
    }
    mqtt->changed_.notify_all();
}

// libmosquitto reports TLS and socket failures only here; open() would otherwise just time out.
void Mqtt::on_log(mosquitto*, void* self, int level, const char* text)
{
    if ((level & (MOSQ_LOG_ERR | MOSQ_LOG_WARNING)) == 0)
    {
        return;
    }
    auto* mqtt = static_cast<Mqtt*>(self);
    std::lock_guard<std::mutex> lock(mqtt->mutex_);
    mqtt->last_log_ = text;
}

bool Mqtt::open(const BrokerConfig& config,
                std::chrono::milliseconds timeout,
                const std::string& receive_topic)
{
    close();
    receive_topic_ = receive_topic;
    ensure_library();

    mosq_ = mosquitto_new(config.client_id.c_str(), true, this);
    if (mosq_ == nullptr)
    {
        last_error_ = "mosquitto_new failed";
        return false;
    }
    mosquitto_connect_callback_set(mosq_, on_connect);
    mosquitto_publish_callback_set(mosq_, on_publish);
    mosquitto_log_callback_set(mosq_, on_log);
    mosquitto_message_callback_set(mosq_, on_message);
    mosquitto_subscribe_callback_set(mosq_, on_subscribe);
    mosquitto_reconnect_delay_set(mosq_, 1, 5, false);

    int rc = mosquitto_tls_set(mosq_, config.cafile.c_str(), nullptr, nullptr, nullptr, nullptr);
    if (rc == MOSQ_ERR_SUCCESS && !config.user.empty())
    {
        rc = mosquitto_username_pw_set(mosq_, config.user.c_str(), config.password.c_str());
    }
    if (rc == MOSQ_ERR_SUCCESS)
    {
        rc = mosquitto_connect_async(mosq_, config.host.c_str(), config.port, KEEPALIVE_SECONDS);
    }
    if (rc == MOSQ_ERR_SUCCESS)
    {
        rc = mosquitto_loop_start(mosq_);
    }
    if (rc != MOSQ_ERR_SUCCESS)
    {
        last_error_ = std::string("setup: ") + mosquitto_strerror(rc);
        close();
        return false;
    }

    std::unique_lock<std::mutex> lock(mutex_);
    if (!changed_.wait_for(lock, timeout, [this] { return connack_seen_; }))
    {
        last_error_ = "no CONNACK from " + config.host + ":" + std::to_string(config.port) + " within " +
                      std::to_string(timeout.count()) + " ms";
        if (!last_log_.empty())
        {
            last_error_ += " (" + last_log_ + ")";
        }
        lock.unlock();
        close();
        return false;
    }
    if (connack_rc_ != 0)
    {
        last_error_ = std::string("broker refused the connection: ") + mosquitto_connack_string(connack_rc_);
        lock.unlock();
        close();
        return false;
    }
    if (!receive_topic_.empty() &&
        (!changed_.wait_for(lock, timeout, [this] { return suback_seen_; }) || !suback_ok_))
    {
        last_error_ = "MQTT broker did not grant the requested QoS 1 subscription";
        lock.unlock();
        close();
        return false;
    }
    last_error_.clear();
    return true;
}

bool Mqtt::publish(const std::string& topic,
                   const uint8_t* data,
                   std::size_t size,
                   int qos,
                   std::chrono::milliseconds timeout)
{
    if (mosq_ == nullptr)
    {
        last_error_ = "MQTT client is not open";
        return false;
    }
    int mid = 0;
    const int rc = mosquitto_publish(mosq_, &mid, topic.c_str(), static_cast<int>(size), data, qos, false);
    if (rc != MOSQ_ERR_SUCCESS)
    {
        last_error_ = std::string("publish: ") + mosquitto_strerror(rc);
        return false;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    if (!changed_.wait_for(lock, timeout, [this, mid] { return acked_mid_ == mid; }))
    {
        last_error_ = "publish: completion timed out after " + std::to_string(timeout.count()) + " ms";
        return false;
    }
    last_error_.clear();
    return true;
}

void Mqtt::close()
{
    if (mosq_ == nullptr)
    {
        return;
    }
    mosquitto_disconnect(mosq_);
    mosquitto_loop_stop(mosq_, true);
    mosquitto_destroy(mosq_);
    mosq_ = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    connack_seen_ = false;
    connack_rc_ = 0;
    suback_seen_ = false;
    suback_ok_ = false;
    acked_mid_ = -1;
    last_log_.clear();
    receive_topic_.clear();
    received_ = {};
}
