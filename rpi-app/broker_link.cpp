#include "broker_link.hpp"

#include <cstdio>

namespace
{
constexpr auto RETRY_INTERVAL = std::chrono::seconds(10);
constexpr auto RETRY_TIMEOUT = std::chrono::seconds(2);
constexpr auto PATH_DOWN_AFTER = std::chrono::seconds(3);
constexpr auto FAILOVER_TIMEOUT = std::chrono::seconds(3);

// One line on stdout, flushed at once: the path events are read from the log while edge runs.
void say(const std::string& line)
{
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

std::string address(const std::string& host, uint16_t port) { return host + ":" + std::to_string(port); }
} // namespace

bool BrokerLink::open(const BrokerConfig& config,
                      std::chrono::milliseconds timeout,
                      const std::vector<std::string>& filters)
{
    config_ = config;
    timeout_ = timeout;
    filters_ = filters;
    retrying_ = false;
    down_since_.reset();
    if (config_.paths.empty())
    {
        selector_.reset();
        return attempt(config_, timeout);
    }
    std::vector<std::string> names;
    for (const BrokerPath& path : config_.paths)
    {
        names.push_back(path.name);
    }
    selector_.emplace(std::move(names));
    for (const BrokerPath& path : config_.paths)
    {
        if (attempt_path(path, timeout))
        {
            return true;
        }
        selector_->down(path.name);
    }
    return false;
}

void BrokerLink::keep_retrying() { retrying_ = true; }

bool BrokerLink::is_open() const { return mqtt_.is_open(); }

bool BrokerLink::publish(const std::string& topic, const uint8_t* data, std::size_t size, int qos)
{
    if (mqtt_.publish(topic, data, size, qos))
    {
        return true;
    }
    last_error_ = mqtt_.last_error();
    return false;
}

std::optional<MqttMessage> BrokerLink::next_message()
{
    if (!mqtt_.is_open())
    {
        return std::nullopt;
    }
    return mqtt_.next_message();
}

int BrokerLink::wake_fd() const { return mqtt_.is_open() ? mqtt_.wake_fd() : -1; }

const std::string& BrokerLink::last_error() const { return last_error_; }

const std::string& BrokerLink::host() const { return host_; }

uint16_t BrokerLink::port() const { return port_; }

void BrokerLink::tick(std::chrono::steady_clock::time_point now)
{
    if (!mqtt_.is_open())
    {
        if (retrying_)
        {
            tick_retry(now);
        }
        return;
    }
    if (config_.paths.size() >= 2)
    {
        tick_paths(now);
    }
}

// One open attempt; every attempt, successful or not, moves last_attempt_ and the address.
bool BrokerLink::attempt(const BrokerConfig& config, std::chrono::milliseconds timeout)
{
    last_attempt_ = std::chrono::steady_clock::now();
    host_ = config.host;
    port_ = config.port;
    if (mqtt_.open(config, timeout, filters_))
    {
        last_error_.clear();
        return true;
    }
    last_error_ = mqtt_.last_error();
    return false;
}

bool BrokerLink::attempt_path(const BrokerPath& path, std::chrono::milliseconds timeout)
{
    BrokerConfig candidate = config_;
    candidate.host = path.host;
    candidate.port = path.port;
    return attempt(candidate, timeout);
}

const BrokerPath* BrokerLink::find_path(const std::string& name) const
{
    for (const BrokerPath& path : config_.paths)
    {
        if (path.name == name)
        {
            return &path;
        }
    }
    return nullptr;
}

// Case 1: after keep_retrying(), at most one round every RETRY_INTERVAL, in list order for paths.
void BrokerLink::tick_retry(std::chrono::steady_clock::time_point now)
{
    if (last_attempt_ && now - *last_attempt_ < RETRY_INTERVAL)
    {
        return;
    }
    if (config_.paths.empty())
    {
        if (attempt(config_, RETRY_TIMEOUT))
        {
            retrying_ = false;
            say("edge: connected to " + address(host_, port_));
        }
        return;
    }
    for (const BrokerPath& path : config_.paths)
    {
        if (attempt_path(path, RETRY_TIMEOUT))
        {
            retrying_ = false;
            selector_->up(path.name);
            say("edge: switched to path " + path.name + " (" + address(host_, port_) + ")");
            return;
        }
    }
}

// Case 3: the session is open with two or more paths. Connected is checked every tick; a session that
// stays disconnected for PATH_DOWN_AFTER starts the failover.
void BrokerLink::tick_paths(std::chrono::steady_clock::time_point now)
{
    if (mqtt_.connected())
    {
        down_since_.reset();
        return;
    }
    if (!down_since_)
    {
        down_since_ = now;
        return;
    }
    if (now - *down_since_ >= PATH_DOWN_AFTER)
    {
        down_since_.reset();
        fail_over();
    }
}

// Marks the current path down, then tries the working paths in list order. The selector's current path
// after each down() is the first working one, so the loop walks exactly those. A path that comes back
// is not taken while another one works (no failback).
void BrokerLink::fail_over()
{
    const std::string lost = selector_->current();
    say("edge: path " + lost + " down");
    selector_->down(lost);
    mqtt_.close();
    // find_path() returns nullptr for "ALL_PATHS_DOWN", which ends the loop.
    while (const BrokerPath* path = find_path(selector_->current()))
    {
        if (attempt_path(*path, FAILOVER_TIMEOUT))
        {
            say("edge: switched to path " + path->name + " (" + address(host_, port_) + ")");
            return;
        }
        say("edge: path " + path->name + " down");
        selector_->down(path->name);
    }
    say("edge: all paths down");
    keep_retrying();
}
