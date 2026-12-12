#pragma once

#include "lmash.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// UART framing of LMash v1 (contract K-1, protocol/spec/uart-framing-v1.md):
//   A5 5A | LEN (= 54) | payload (54 bytes) | CRC-16/CCITT-FALSE over LEN + payload, little-endian.
constexpr std::size_t UART_FRAME_SIZE = 59;

uint16_t crc16_ccitt_false(const uint8_t* data, std::size_t size);

// The K-1 frame around one LMash payload (LMASH_V1_SIZE bytes): the inverse of UartDeframer.
std::array<uint8_t, UART_FRAME_SIZE> uart_frame_encode(const uint8_t* payload);

// Incremental receiver: bytes go in as they arrive, accepted payloads and errors come out in stream
// order. A bad LEN or CRC drops one 0xA5 and resumes the search from the next byte, so a short or
// garbled frame costs only itself, not every frame after it.
class UartDeframer
{
public:
    enum class Status
    {
        Ok,
        BadLength,
        BadCrc
    };

    struct Item
    {
        Status status;
        std::array<uint8_t, LMASH_V1_SIZE> payload; // only meaningful for Status::Ok
    };

    struct Stats
    {
        std::size_t bad_crc {0};
        std::size_t bad_length {0};
        std::size_t discarded {0};
    };

    std::vector<Item> feed(const uint8_t* data, std::size_t size);

    std::size_t pending() const { return buffer_.size(); }
    const Stats& stats() const { return stats_; }

private:
    enum class Verdict
    {
        Pending,
        NotSof,
        BadLength,
        BadCrc,
        Ok
    };

    Verdict verdict_at(std::size_t at) const;

    std::vector<uint8_t> buffer_;
    Stats stats_;
};
