#include "uart_framing.hpp"

#include <algorithm>

namespace
{
constexpr uint8_t SOF0 = 0xA5;
constexpr uint8_t SOF1 = 0x5A;
constexpr std::size_t LEN_AT = 2;
constexpr std::size_t PAYLOAD_AT = 3;
constexpr std::size_t CRC_AT = PAYLOAD_AT + LMASH_V1_SIZE;
} // namespace

uint16_t crc16_ccitt_false(const uint8_t* data, std::size_t size)
{
    uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i)
    {
        crc ^= static_cast<uint16_t>(data[i] << 8);
        for (int bit = 0; bit < 8; ++bit)
        {
            crc =
                (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

std::array<uint8_t, UART_FRAME_SIZE> uart_frame_encode(const uint8_t* payload)
{
    std::array<uint8_t, UART_FRAME_SIZE> frame {};
    frame[0] = SOF0;
    frame[1] = SOF1;
    frame[LEN_AT] = static_cast<uint8_t>(LMASH_V1_SIZE);
    std::copy_n(payload, LMASH_V1_SIZE, frame.begin() + PAYLOAD_AT);
    const uint16_t crc = crc16_ccitt_false(frame.data() + LEN_AT, 1 + LMASH_V1_SIZE);
    frame[CRC_AT] = static_cast<uint8_t>(crc & 0xFF);
    frame[CRC_AT + 1] = static_cast<uint8_t>(crc >> 8);
    return frame;
}

UartDeframer::Verdict UartDeframer::verdict_at(std::size_t at) const
{
    const std::size_t left = buffer_.size() - at;
    if (left < 2)
    {
        return Verdict::Pending;
    }
    if (buffer_[at + 1] != SOF1)
    {
        return Verdict::NotSof;
    }
    if (left < PAYLOAD_AT)
    {
        return Verdict::Pending;
    }
    if (buffer_[at + LEN_AT] != LMASH_V1_SIZE)
    {
        return Verdict::BadLength;
    }
    if (left < UART_FRAME_SIZE)
    {
        return Verdict::Pending;
    }
    const uint16_t sent = static_cast<uint16_t>(buffer_[at + CRC_AT] | (buffer_[at + CRC_AT + 1] << 8));
    const uint16_t computed = crc16_ccitt_false(buffer_.data() + at + LEN_AT, 1 + LMASH_V1_SIZE);
    return sent == computed ? Verdict::Ok : Verdict::BadCrc;
}

std::vector<UartDeframer::Item> UartDeframer::feed(const uint8_t* data, std::size_t size)
{
    buffer_.insert(buffer_.end(), data, data + size);
    std::vector<Item> items;
    std::size_t i = 0;
    while (i < buffer_.size())
    {
        const auto start = std::find(buffer_.begin() + static_cast<std::ptrdiff_t>(i), buffer_.end(), SOF0);
        const std::size_t at = static_cast<std::size_t>(start - buffer_.begin());
        stats_.discarded += at - i;
        i = at;
        if (at == buffer_.size())
        {
            break;
        }
        const Verdict verdict = verdict_at(at);
        if (verdict == Verdict::Pending)
        {
            break;
        }
        if (verdict == Verdict::Ok)
        {
            Item item {Status::Ok, {}};
            std::copy_n(buffer_.begin() + static_cast<std::ptrdiff_t>(at + PAYLOAD_AT),
                        LMASH_V1_SIZE,
                        item.payload.begin());
            items.push_back(item);
            i += UART_FRAME_SIZE;
            continue;
        }
        if (verdict == Verdict::BadLength || verdict == Verdict::BadCrc)
        {
            ++(verdict == Verdict::BadLength ? stats_.bad_length : stats_.bad_crc);
            items.push_back({verdict == Verdict::BadLength ? Status::BadLength : Status::BadCrc, {}});
        }
        ++stats_.discarded;
        ++i;
    }
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(i));
    return items;
}
