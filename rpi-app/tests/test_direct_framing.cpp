// Direct framing (protocol/spec/direct-v1.md): every case of protocol/vectors/direct/direct-v1.json, fed
// whole and one byte at a time, must give the same bodies, error class and pending bytes. Plus the
// frame round trip and the error class names.
#include "../direct_framing.hpp"
#include "test_util.hpp"
#include "ut.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace
{
struct Outcome
{
    std::string bodies; // hex bodies, joined with ','
    std::string error;
    std::size_t pending {0};
};

// Feeds the stream in one piece, or one byte per feed, draining next() after every feed.
Outcome run(const std::vector<uint8_t>& stream, bool byte_by_byte)
{
    DirectDeframer deframer;
    Outcome out;
    std::vector<uint8_t> body;
    const std::size_t step = byte_by_byte ? 1 : std::max<std::size_t>(stream.size(), 1);
    for (std::size_t i = 0; i < stream.size(); i += step)
    {
        deframer.feed(stream.data() + i, std::min(step, stream.size() - i));
        while (deframer.next(body))
        {
            out.bodies += (out.bodies.empty() ? "" : ",") + testutil::to_hex(body);
        }
    }
    out.error = direct_error_name(deframer.error());
    out.pending = deframer.pending();
    return out;
}

std::string expected_bodies(json_object* item)
{
    json_object* messages = nullptr;
    json_object_object_get_ex(item, "messagesHex", &messages);
    std::string joined;
    for (std::size_t i = 0; i < json_object_array_length(messages); ++i)
    {
        const char* hex = json_object_get_string(json_object_array_get_idx(messages, i));
        joined += (joined.empty() ? "" : ",") + std::string(hex);
    }
    return joined;
}

// "error": null in the vector means no error, which the deframer names "".
std::string expected_error(json_object* item)
{
    json_object* value = nullptr;
    if (!json_object_object_get_ex(item, "error", &value) || json_object_is_type(value, json_type_null))
    {
        return "";
    }
    return json_object_get_string(value);
}

void check_case(json_object* item, bool byte_by_byte)
{
    // A record without one of these keys would otherwise compare against an empty default and pass.
    const bool complete = testutil::has(item, "streamHex") && testutil::has(item, "messagesHex") &&
                          testutil::has(item, "error") && testutil::has(item, "pendingBytes");
    CHECK(complete);
    if (!complete)
    {
        return;
    }
    const std::string name = testutil::text(item, "name");
    const Outcome out = run(testutil::from_hex(testutil::text(item, "streamHex")), byte_by_byte);
    CHECK_EQ(out.bodies, expected_bodies(item));
    CHECK_EQ(out.error, expected_error(item));
    CHECK_EQ(out.pending, static_cast<std::size_t>(testutil::number(item, "pendingBytes")));
    if (ut::failures() != 0)
    {
        const char* mode = byte_by_byte ? "byte by byte" : "whole";
        std::fprintf(stderr, "  in vector %s, %s\n", name.c_str(), mode);
    }
}

void vectors(bool byte_by_byte)
{
    json_object* root = testutil::load_vectors("direct/direct-v1.json");
    CHECK(root != nullptr);
    if (root == nullptr)
    {
        return;
    }
    CHECK(json_object_array_length(root) >= 6);
    for (std::size_t i = 0; i < json_object_array_length(root); ++i)
    {
        check_case(json_object_array_get_idx(root, i), byte_by_byte);
    }
    json_object_put(root);
}

void vectors_whole() { vectors(false); }
void vectors_byte_by_byte() { vectors(true); }

// Whatever direct_frame() writes, the deframer gives back, whole or one byte at a time.
void frame_round_trips()
{
    std::vector<uint8_t> body(92);
    for (std::size_t i = 0; i < body.size(); ++i)
    {
        body[i] = static_cast<uint8_t>(i * 7 + 1);
    }
    const auto frame = direct_frame(body.data(), body.size());
    CHECK_EQ(frame.size(), std::size_t(94));
    CHECK_EQ(static_cast<int>(frame[0]), 0);
    CHECK_EQ(static_cast<int>(frame[1]), 92);
    CHECK_EQ(run(frame, false).bodies, testutil::to_hex(body));
    CHECK_EQ(run(frame, true).bodies, testutil::to_hex(body));
}

// A header of any length other than 54 and 92 is refused as BAD_LENGTH, before any body byte arrives.
// 0x0136 has low byte 0x36 (54): it must not be taken for the plaintext length.
void other_lengths_are_bad_length()
{
    for (const bool byte_by_byte : {false, true})
    {
        const Outcome long_head = run(std::vector<uint8_t> {0x01, 0x5C}, byte_by_byte);
        CHECK_EQ(long_head.error, std::string("BAD_LENGTH"));
        CHECK_EQ(long_head.bodies, std::string(""));
        const Outcome decimal_310 = run(std::vector<uint8_t> {0x01, 0x36}, byte_by_byte);
        CHECK_EQ(decimal_310.error, std::string("BAD_LENGTH"));
        CHECK_EQ(decimal_310.bodies, std::string(""));
    }
}

// Once the deframer has failed, more input changes neither its error nor its pending bytes.
void feed_after_error_changes_nothing()
{
    DirectDeframer deframer;
    const uint8_t plaintext_head[] = {0x00, 0x36};
    deframer.feed(plaintext_head, sizeof plaintext_head);
    CHECK(deframer.error() == DirectFrameError::PlaintextForbidden);
    CHECK_EQ(deframer.pending(), std::size_t(0));

    const uint8_t more[] = {0x00, 0x5C, 0x01, 0x02};
    deframer.feed(more, sizeof more);
    CHECK(deframer.error() == DirectFrameError::PlaintextForbidden);
    CHECK_EQ(deframer.pending(), std::size_t(0));
    std::vector<uint8_t> body;
    CHECK(!deframer.next(body));
}

// The length prefix of a 92-byte body is 00 5C, big-endian, and the body follows it unchanged.
void frame_of_92_bytes_has_length_prefix()
{
    const std::vector<uint8_t> body(92, 0xAB);
    const auto frame = direct_frame(body.data(), body.size());
    CHECK_EQ(frame.size(), std::size_t(94));
    CHECK_EQ(static_cast<int>(frame[0]), 0x00);
    CHECK_EQ(static_cast<int>(frame[1]), 0x5C);
    CHECK(std::equal(body.begin(), body.end(), frame.begin() + 2));
}

void error_names()
{
    CHECK_EQ(std::string(direct_error_name(DirectFrameError::None)), std::string(""));
    CHECK_EQ(std::string(direct_error_name(DirectFrameError::PlaintextForbidden)),
             std::string("PLAINTEXT_FORBIDDEN"));
    CHECK_EQ(std::string(direct_error_name(DirectFrameError::BadLength)), std::string("BAD_LENGTH"));
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"vectors_whole", vectors_whole},
        {"vectors_byte_by_byte", vectors_byte_by_byte},
        {"frame_round_trips", frame_round_trips},
        {"other_lengths_are_bad_length", other_lengths_are_bad_length},
        {"feed_after_error_changes_nothing", feed_after_error_changes_nothing},
        {"frame_of_92_bytes_has_length_prefix", frame_of_92_bytes_has_length_prefix},
        {"error_names", error_names},
    };
    return ut::run(cases);
}
