// UART framing (contract K-1): every case of protocol/vectors/uart/uart-framing-v1.json, fed to the
// deframer whole and byte by byte (a pty delivers arbitrary chunks), plus the CRC check value.
#include "../uart_framing.hpp"
#include "ut.hpp"

#include <json-c/json.h>

#include <algorithm>
#include <string>
#include <vector>

#ifndef PROTOCOL_VECTORS_DIR
#error "PROTOCOL_VECTORS_DIR must point at protocol/vectors"
#endif

namespace
{
std::vector<uint8_t> from_hex(const std::string& hex)
{
    std::vector<uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
    {
        out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

std::string to_hex(const uint8_t* data, std::size_t size)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < size; ++i)
    {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 0x0F];
    }
    return out;
}

int field(json_object* item, const char* key)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(item, key, &value) ? json_object_get_int(value) : -1;
}

std::string text(json_object* item, const char* key)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(item, key, &value) ? json_object_get_string(value) : "";
}

// Returns accepted payloads as hex; `chunk` 0 feeds the whole stream at once.
std::vector<std::string> run(UartDeframer& deframer, const std::vector<uint8_t>& stream, std::size_t chunk)
{
    std::vector<std::string> payloads;
    const std::size_t step = chunk == 0 ? stream.size() : chunk;
    for (std::size_t i = 0; i < stream.size(); i += step)
    {
        const std::size_t size = std::min(step, stream.size() - i);
        for (const auto& item : deframer.feed(stream.data() + i, size))
        {
            if (item.status == UartDeframer::Status::Ok)
            {
                payloads.push_back(to_hex(item.payload.data(), item.payload.size()));
            }
        }
    }
    return payloads;
}

void check_case(json_object* item, std::size_t chunk)
{
    const std::string name = text(item, "name");
    UartDeframer deframer;
    const auto payloads = run(deframer, from_hex(text(item, "streamHex")), chunk);
    json_object* expected = nullptr;
    json_object_object_get_ex(item, "payloadsHex", &expected);
    CHECK_EQ(payloads.size(), json_object_array_length(expected));
    for (std::size_t i = 0; i < payloads.size() && i < json_object_array_length(expected); ++i)
    {
        CHECK_EQ(payloads[i], std::string(json_object_get_string(json_object_array_get_idx(expected, i))));
    }
    CHECK_EQ(static_cast<int>(deframer.stats().bad_crc), field(item, "badCrc"));
    CHECK_EQ(static_cast<int>(deframer.stats().bad_length), field(item, "badLength"));
    CHECK_EQ(static_cast<int>(deframer.stats().discarded), field(item, "discardedBytes"));
    CHECK_EQ(static_cast<int>(deframer.pending()), field(item, "pendingBytes"));
    if (ut::failures() != 0)
    {
        std::fprintf(stderr, "  in vector %s, chunk %zu\n", name.c_str(), chunk);
    }
}

void vectors(std::size_t chunk)
{
    json_object* root = json_object_from_file(PROTOCOL_VECTORS_DIR "/uart/uart-framing-v1.json");
    CHECK(root != nullptr);
    if (root == nullptr)
    {
        return;
    }
    CHECK(json_object_array_length(root) >= 8);
    for (std::size_t i = 0; i < json_object_array_length(root); ++i)
    {
        check_case(json_object_array_get_idx(root, i), chunk);
    }
    json_object_put(root);
}

void vectors_whole() { vectors(0); }
void vectors_byte_by_byte() { vectors(1); }
void vectors_in_7_byte_chunks() { vectors(7); }

// The encoder against the vector: "one-frame" is exactly one K-1 frame of the payload it lists.
void encode_matches_the_one_frame_vector()
{
    json_object* root = json_object_from_file(PROTOCOL_VECTORS_DIR "/uart/uart-framing-v1.json");
    CHECK(root != nullptr);
    if (root == nullptr)
    {
        return;
    }
    json_object* item = json_object_array_get_idx(root, 0);
    CHECK_EQ(text(item, "name"), std::string("one-frame"));
    json_object* payloads = nullptr;
    json_object_object_get_ex(item, "payloadsHex", &payloads);
    const auto payload = from_hex(json_object_get_string(json_object_array_get_idx(payloads, 0)));
    CHECK_EQ(payload.size(), LMASH_V1_SIZE);
    const auto frame = uart_frame_encode(payload.data());
    CHECK_EQ(to_hex(frame.data(), frame.size()), text(item, "streamHex"));
    json_object_put(root);
}

// Whatever the encoder writes, the deframer takes back, whole or one byte at a time.
void encode_then_deframe_round_trips()
{
    std::vector<uint8_t> payload(LMASH_V1_SIZE);
    for (std::size_t i = 0; i < payload.size(); ++i)
    {
        payload[i] = static_cast<uint8_t>(0xA5 ^ (i * 37));
    }
    payload[0] = 0xA5;
    payload[1] = 0x5A;
    const auto frame = uart_frame_encode(payload.data());
    CHECK_EQ(frame.size(), UART_FRAME_SIZE);
    for (const std::size_t chunk : {std::size_t(0), std::size_t(1)})
    {
        UartDeframer deframer;
        const auto taken = run(deframer, std::vector<uint8_t>(frame.begin(), frame.end()), chunk);
        CHECK_EQ(taken.size(), std::size_t(1));
        CHECK_EQ(taken.empty() ? std::string() : taken[0], to_hex(payload.data(), payload.size()));
        CHECK_EQ(deframer.stats().discarded, std::size_t(0));
    }
}

void crc_check_value()
{
    const std::string check = "123456789";
    CHECK_EQ(crc16_ccitt_false(reinterpret_cast<const uint8_t*>(check.data()), check.size()), 0x29B1);
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"vectors_whole", vectors_whole},
        {"vectors_byte_by_byte", vectors_byte_by_byte},
        {"vectors_in_7_byte_chunks", vectors_in_7_byte_chunks},
        {"encode_matches_the_one_frame_vector", encode_matches_the_one_frame_vector},
        {"encode_then_deframe_round_trips", encode_then_deframe_round_trips},
        {"crc_check_value", crc_check_value},
    };
    return ut::run(cases);
}
