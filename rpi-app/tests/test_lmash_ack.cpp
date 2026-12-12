// LMash v1 extensions of wave 3 (protocol/spec/lmash-v1.md, "ACK" and "WIPE"): the topic of the ACK and
// WIPE vectors, QoS 1 for an ACK, and the accessors edge uses to route a downlink command. Pure functions.
#include "../lmash.hpp"
#include "test_util.hpp"
#include "ut.hpp"

#include <array>
#include <string>

namespace
{
using testutil::from_hex;
using Frame = std::array<uint8_t, LMASH_V1_SIZE>;

struct Header
{
    uint8_t message_type {0};
    uint8_t flags {0};
    uint64_t device_serial {0};
    uint64_t destination_id {0};
};

// Little-endian store of the 8-byte ids at their offsets (serial 13, destination 29).
Frame encode(const Header& h)
{
    Frame frame {};
    frame[0] = 1;
    frame[1] = h.message_type;
    frame[3] = h.flags;
    for (std::size_t i = 0; i < 8; ++i)
    {
        frame[13 + i] = static_cast<uint8_t>(h.device_serial >> (8 * i));
        frame[29 + i] = static_cast<uint8_t>(h.destination_id >> (8 * i));
    }
    return frame;
}

std::string wire_of(const char* file)
{
    json_object* doc = testutil::load_vectors(file);
    CHECK(doc != nullptr);
    const std::string wire = testutil::text(doc, "wireHex");
    json_object_put(doc);
    return wire;
}

void check_vector(const char* file, const char* type)
{
    const auto wire = from_hex(wire_of(file));
    CHECK_EQ(wire.size(), LMASH_V1_SIZE);
    std::string topic;
    std::string error;
    CHECK(lmash_topic("r", wire.data(), wire.size(), topic, error));
    CHECK(topic.rfind(std::string("r/") + type + "/to/", 0) == 0);
}

void vector_ack_topic() { check_vector("ack-v1.json", "telemetry"); }
void vector_ack_received_topic() { check_vector("ack-received-v1.json", "telemetry"); }
void vector_ack_rejected_topic() { check_vector("ack-rejected-v1.json", "telemetry"); }
void vector_command_wipe_topic() { check_vector("command-wipe-v1.json", "command"); }

void qos_ack_telemetry_is_one()
{
    Header h;
    h.message_type = 0;
    h.flags = 0x40;
    const Frame frame = encode(h);
    CHECK_EQ(lmash_qos(frame.data()), 1);
}

// Only bit 0x40 lifts telemetry to QoS 1; every other flag value, 0x80 (CHECK_IN_RESPONSE) included, stays 0.
void qos_follows_the_ack_bit_for_every_flags_value()
{
    for (int flags = 0; flags < 256; ++flags)
    {
        Header h;
        h.flags = static_cast<uint8_t>(flags);
        h.message_type = 0;
        CHECK_EQ(lmash_qos(encode(h).data()), (flags & 0x40) != 0 ? 1 : 0);
        h.message_type = 1;
        CHECK_EQ(lmash_qos(encode(h).data()), 1);
    }
}

void qos_of_protocol_vectors()
{
    static const char* const files[] = {
        "telemetry-v1.json",
        "telemetry-check-in-response-v1.json",
        "ack-v1.json",
        "ack-received-v1.json",
        "ack-rejected-v1.json",
        "command-return-v1.json",
        "command-check-in-v1.json",
        "command-wipe-v1.json",
    };
    static const int qos[] = {0, 0, 1, 1, 1, 1, 1, 1};
    for (std::size_t i = 0; i < sizeof qos / sizeof qos[0]; ++i)
    {
        const auto wire = from_hex(wire_of(files[i]));
        CHECK_EQ(wire.size(), LMASH_V1_SIZE);
        CHECK_EQ(lmash_qos(wire.data()), qos[i]);
    }
}

void check_gives_the_receive_errors_of_the_topic_function()
{
    Frame frame = encode(Header {});
    std::string error;
    CHECK(lmash_check(frame.data(), frame.size(), error));
    CHECK(!lmash_check(frame.data(), 53, error));
    CHECK_EQ(error, std::string("frame is 53 bytes, expected 54"));
    CHECK(!lmash_check(nullptr, LMASH_V1_SIZE, error));
    frame[0] = 2;
    CHECK(!lmash_check(frame.data(), frame.size(), error));
    CHECK_EQ(error, std::string("unsupported LMash version 2"));
    frame[0] = 1;
    frame[1] = 2;
    CHECK(!lmash_check(frame.data(), frame.size(), error));
    CHECK_EQ(error, std::string("unknown messageType 2"));
}

void command_and_destination_accessors()
{
    Header h;
    h.message_type = 1;
    h.destination_id = 0x0123456789ABCDEFull;
    h.device_serial = 0x1111111111111111ull;
    Frame frame = encode(h);
    CHECK(lmash_is_command(frame.data()));
    CHECK(lmash_destination(frame.data()) == 0x0123456789ABCDEFull);
    frame[1] = 0;
    CHECK(!lmash_is_command(frame.data()));
    const auto wipe = from_hex(wire_of("command-wipe-v1.json"));
    CHECK(lmash_is_command(wipe.data()));
    CHECK(lmash_destination(wipe.data()) == 2055410180ull);
}

} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"vector_ack_topic", vector_ack_topic},
        {"vector_ack_received_topic", vector_ack_received_topic},
        {"vector_ack_rejected_topic", vector_ack_rejected_topic},
        {"vector_command_wipe_topic", vector_command_wipe_topic},
        {"qos_ack_telemetry_is_one", qos_ack_telemetry_is_one},
        {"qos_follows_the_ack_bit_for_every_flags_value", qos_follows_the_ack_bit_for_every_flags_value},
        {"qos_of_protocol_vectors", qos_of_protocol_vectors},
        {"check_gives_the_receive_errors_of_the_topic_function",
         check_gives_the_receive_errors_of_the_topic_function},
        {"command_and_destination_accessors", command_and_destination_accessors},
    };
    return ut::run(cases);
}
