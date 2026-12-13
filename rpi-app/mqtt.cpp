#include "mqtt.hpp"

#include <mosquitto.h>

#include <fcntl.h>
#include <unistd.h>

#include <cstring>

namespace
{
void ensure_library()
{
    static const int initialised = mosquitto_lib_init();
    (void)initialised;
}

constexpr int KEEPALIVE_SECONDS = 30;

// Both ends non-blocking and close-on-exec: the writer is libmosquitto's thread, which must never stall.
bool make_wake_pipe(int fds[2])
{
    if (::pipe(fds) != 0)
    {
        return false;
    }
    for (int i = 0; i < 2; ++i)
    {
        fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    return true;
}
} // namespace

void Mqtt::on_connect(mosquitto* mosq, void* self, int rc)
{
    auto* mqtt = static_cast<Mqtt*>(self);
    {
        std::lock_guard<std::mutex> lock(mqtt->mutex_);
        mqtt->connack_seen_ = true;
        mqtt->connack_rc_ = rc;
        mqtt->connected_ = rc == 0;
    }
    if (rc == 0)
    {
        for (const std::string& topic : mqtt->receive_topics_)
        {
            if (mosquitto_subscribe(mosq, nullptr, topic.c_str(), 1) != MOSQ_ERR_SUCCESS)
            {
                on_subscribe(mosq, self, 0, 0, nullptr);
            }
        }
    }
    mqtt->changed_.notify_all();
}

void Mqtt::on_disconnect(mosquitto*, void* self, int) { static_cast<Mqtt*>(self)->connected_ = false; }

void Mqtt::on_subscribe(mosquitto*, void* self, int, int count, const int* granted_qos)
{
    auto* mqtt = static_cast<Mqtt*>(self);
    {
        std::lock_guard<std::mutex> lock(mqtt->mutex_);
        ++mqtt->subacks_seen_;
        mqtt->suback_ok_ = mqtt->suback_ok_ && count == 1 && granted_qos[0] == 1;
    }
    mqtt->changed_.notify_all();
}

void Mqtt::on_message(mosquitto*, void* self, const mosquitto_message* message)
{
    // A retained message is a replay of an old one, wrong for a command; but a config request (K-4) is
    // retained on purpose, so the device that was off when it was sent still gets it (the version rule
    // makes a replay of an applied one harmless).
    const bool replay_wanted = message->retain && std::strstr(message->topic, "/config/to/") != nullptr;
    if ((message->retain && !replay_wanted) || message->payloadlen <= 0 || message->payloadlen > 1024)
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
        std::string payload(static_cast<const char*>(message->payload),
                            static_cast<std::size_t>(message->payloadlen));
        mqtt->received_.push({message->topic, std::move(payload)});
        // After the push and under the lock, so next_message() never clears a byte it has no message for.
        if (mqtt->wake_[1] >= 0)
        {
            const char byte = 1;
            (void)!::write(mqtt->wake_[1], &byte, 1);
        }
    }
    mqtt->changed_.notify_all();
}

std::optional<MqttMessage> Mqtt::next_message()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (received_.empty())
    {
        char drain[16];
        while (wake_[0] >= 0 && ::read(wake_[0], drain, sizeof drain) > 0)
        {
        }
        return std::nullopt;
    }
    auto result = std::move(received_.front());
    received_.pop();
    return result;
}

std::optional<std::string> Mqtt::receive(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!changed_.wait_for(lock, timeout, [this] { return !received_.empty(); }))
    {
        return std::nullopt;
    }
    auto result = std::move(received_.front().payload);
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

void Mqtt::set_callbacks()
{
    mosquitto_connect_callback_set(mosq_, on_connect);
    mosquitto_disconnect_callback_set(mosq_, on_disconnect);
    mosquitto_publish_callback_set(mosq_, on_publish);
    mosquitto_log_callback_set(mosq_, on_log);
    mosquitto_message_callback_set(mosq_, on_message);
    mosquitto_subscribe_callback_set(mosq_, on_subscribe);
    mosquitto_reconnect_delay_set(mosq_, 1, 5, false);
}

// TLS, login, the asynchronous connect and the network thread; returns the first libmosquitto error.
int Mqtt::start_connection(const BrokerConfig& config)
{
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
    return rc;
}

bool Mqtt::open(const BrokerConfig& config,
                std::chrono::milliseconds timeout,
                const std::string& receive_topic)
{
    std::vector<std::string> topics;
    if (!receive_topic.empty())
    {
        topics.push_back(receive_topic);
    }
    return open(config, timeout, topics);
}

bool Mqtt::open(const BrokerConfig& config,
                std::chrono::milliseconds timeout,
                const std::vector<std::string>& receive_topics)
{
    close();
    receive_topics_ = receive_topics;
    ensure_library();
    if (!receive_topics_.empty() && !make_wake_pipe(wake_))
    {
        last_error_ = "cannot create the wake-up pipe";
        return false;
    }

    mosq_ = mosquitto_new(config.client_id.c_str(), true, this);
    if (mosq_ == nullptr)
    {
        last_error_ = "mosquitto_new failed";
        return false;
    }
    set_callbacks();

    const int rc = start_connection(config);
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
    const std::size_t wanted = receive_topics_.size();
    const auto all_answered = [this, wanted] { return subacks_seen_ >= wanted; };
    if (wanted > 0 && (!changed_.wait_for(lock, timeout, all_answered) || !suback_ok_))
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
    connected_ = false;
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
    subacks_seen_ = 0;
    suback_ok_ = true;
    acked_mid_ = -1;
    last_log_.clear();
    receive_topics_.clear();
    for (int& fd : wake_)
    {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
    }
    received_ = {};
}
