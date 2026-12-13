#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

// Window of the last 256 (deviceSerial, sequence) pairs seen on any channel: a logical message that has
// already arrived (MQTT or direct, protocol/spec/direct-v1.md rule 6) is not handled twice.
class SeenMessages
{
public:
    // true when the pair was not in the window yet; the pair is then remembered, and when the window is
    // full the oldest pair is dropped.
    bool insert(uint64_t serial, uint32_t sequence)
    {
        const std::pair<uint64_t, uint32_t> pair {serial, sequence};
        if (std::find(pairs_.begin(), pairs_.end(), pair) != pairs_.end())
        {
            return false;
        }
        if (pairs_.size() == CAPACITY)
        {
            pairs_.pop_front();
        }
        pairs_.push_back(pair);
        return true;
    }

private:
    static constexpr std::size_t CAPACITY = 256;
    std::deque<std::pair<uint64_t, uint32_t>> pairs_;
};
