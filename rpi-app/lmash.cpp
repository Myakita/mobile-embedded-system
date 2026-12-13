#include "lmash.hpp"

#include <cstdio>

namespace
{
// Offsets from emulator/lmash_v1.py: version, messageType, commandType, flags, ttl (1 byte each),
// sequence and timestamp (4 each), then three 8-byte ids.
constexpr std::size_t VERSION_AT = 0;
constexpr std::size_t MESSAGE_TYPE_AT = 1;
constexpr std::size_t FLAGS_AT = 3;
constexpr uint8_t ACK_FLAG = 0x40;
constexpr std::size_t SEQUENCE_AT = 5;
constexpr std::size_t DEVICE_SERIAL_AT = 13;
constexpr std::size_t DESTINATION_AT = 29;

uint32_t read_u32_le(const uint8_t* data)
{
    uint32_t value = 0;
    for (int i = 3; i >= 0; --i)
    {
        value = (value << 8) | data[i];
    }
    return value;
}

uint64_t read_u64_le(const uint8_t* data)
{
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i)
    {
        value = (value << 8) | data[i];
    }
    return value;
}

std::string hex_id(uint64_t id)
{
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llX", static_cast<unsigned long long>(id));
    return buf;
}

std::string trim_slashes(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && text[begin] == '/')
    {
        ++begin;
    }
    while (end > begin && text[end - 1] == '/')
    {
        --end;
    }
    return text.substr(begin, end - begin);
}
} // namespace

int lmash_qos(const uint8_t* frame)
{
    return frame[MESSAGE_TYPE_AT] != 0 || (frame[FLAGS_AT] & ACK_FLAG) != 0 ? 1 : 0;
}

bool lmash_check(const uint8_t* frame, std::size_t size, std::string& error)
{
    if (frame == nullptr || size != LMASH_V1_SIZE)
    {
        error = "frame is " + std::to_string(size) + " bytes, expected " + std::to_string(LMASH_V1_SIZE);
        return false;
    }
    if (frame[VERSION_AT] != 1)
    {
        error = "unsupported LMash version " + std::to_string(frame[VERSION_AT]);
        return false;
    }
    if (frame[MESSAGE_TYPE_AT] > 1)
    {
        error = "unknown messageType " + std::to_string(frame[MESSAGE_TYPE_AT]);
        return false;
    }
    return true;
}

bool lmash_is_command(const uint8_t* frame) { return frame[MESSAGE_TYPE_AT] == 1; }

uint64_t lmash_destination(const uint8_t* frame) { return read_u64_le(frame + DESTINATION_AT); }

uint64_t lmash_source(const uint8_t* frame) { return read_u64_le(frame + DEVICE_SERIAL_AT); }

uint32_t lmash_sequence(const uint8_t* frame) { return read_u32_le(frame + SEQUENCE_AT); }

bool lmash_topic(
    const std::string& root, const uint8_t* frame, std::size_t size, std::string& topic, std::string& error)
{
    if (!lmash_check(frame, size, error))
    {
        return false;
    }
    const char* type = lmash_is_command(frame) ? "command" : "telemetry";
    topic = trim_slashes(root) + "/" + type + "/to/" + hex_id(read_u64_le(frame + DESTINATION_AT)) +
            "/from/" + hex_id(read_u64_le(frame + DEVICE_SERIAL_AT));
    return true;
}
