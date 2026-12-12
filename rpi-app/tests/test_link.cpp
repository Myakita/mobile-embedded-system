// What edge does to a frame between the broker and the UART (link.hpp): accept_command opens a command
// that came down, protect_frame seals what goes up. The command is protocol/vectors/command-return-v1.json
// (addressed to serial 000000007A831204) sealed under the key of aead-aad-v1.json. Pure functions.
#include "../link.hpp"
#include "test_util.hpp"
#include "ut.hpp"

#include <string>
#include <vector>

namespace
{
using testutil::from_hex;
using Bytes = std::vector<uint8_t>;

const char* const COMMAND_HEX = "010103000466000000b2abe0662102aa1900000000e9030000000000000412837a00000000"
                                "0000000000000000000000000000000000";
const char* const SERIAL = "000000007A831204";
const char* const FROM = "/from/00000000000003E9";
const char* const KEY_HEX = "000102030405060708090a0b0c0d0e0f";

std::string topic_for(const std::string& type, const std::string& serial, const std::string& from = FROM)
{
    return "mesh-a/7F10/21A0/" + type + "/to/" + serial + from;
}

std::string command_topic() { return topic_for("command", SERIAL); }

BrokerConfig config_with_key(bool with_key = true)
{
    BrokerConfig config;
    config.topic_root = "mesh-a/7F10/21A0";
    config.serial = SERIAL;
    if (with_key)
    {
        EnvelopeKey key;
        key.id = 1;
        key.profile = EnvelopeProfile::Aes128Gcm;
        key.key = from_hex(KEY_HEX);
        config.keys.push_back(key);
    }
    return config;
}

Bytes seal(const BrokerConfig& config, const Bytes& frame, const std::string& topic, uint8_t flag = 3)
{
    Bytes envelope;
    const uint8_t iv[ENVELOPE_IV_SIZE] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2};
    CHECK(envelope_seal(
        config.keys.front(), flag, iv, frame.data(), frame.size(), envelope_topic_tail(topic), envelope));
    return envelope;
}

AcceptedCommand accept(const BrokerConfig& config, const std::string& topic, const Bytes& data)
{
    return accept_command(config, topic, data.data(), data.size());
}

void sealed_command_is_accepted()
{
    const BrokerConfig config = config_with_key();
    const Bytes frame = from_hex(COMMAND_HEX);
    const AcceptedCommand command = accept(config, command_topic(), seal(config, frame, command_topic()));
    CHECK(command.ok);
    CHECK(command.reason.empty());
    CHECK(Bytes(command.frame.begin(), command.frame.end()) == frame);
}

void envelope_flag_one_is_accepted_too()
{
    const BrokerConfig config = config_with_key();
    const Bytes frame = from_hex(COMMAND_HEX);
    CHECK(accept(config, command_topic(), seal(config, frame, command_topic(), 1)).ok);
}

void the_vector_envelope_is_accepted()
{
    BrokerConfig config = config_with_key();
    json_object* root = testutil::load_vectors("envelope/aead-aad-v1.json");
    CHECK(root != nullptr);
    if (root == nullptr)
    {
        return;
    }
    json_object* record = json_object_array_get_idx(root, 0);
    const Bytes envelope = from_hex(testutil::text(record, "envelopeHex"));
    const std::string topic = "mesh-a/7F10/" + testutil::text(record, "topicTail");
    CHECK(accept(config, topic, envelope).ok);
    config.serial = "000000007A831205";
    CHECK_EQ(accept(config, topic, envelope).reason, std::string("wrong destination serial"));
    json_object_put(root);
}

void plain_command_needs_a_config_without_keys()
{
    const Bytes frame = from_hex(COMMAND_HEX);
    const AcceptedCommand refused = accept(config_with_key(), command_topic(), frame);
    CHECK(!refused.ok);
    CHECK_EQ(refused.reason, std::string("plaintext not allowed"));
    const AcceptedCommand taken = accept(config_with_key(false), command_topic(), frame);
    CHECK(taken.ok);
    CHECK(Bytes(taken.frame.begin(), taken.frame.end()) == frame);
}

void an_envelope_without_any_key_is_a_bad_key()
{
    const Bytes envelope = seal(config_with_key(), from_hex(COMMAND_HEX), command_topic());
    CHECK_EQ(accept(config_with_key(false), command_topic(), envelope).reason, std::string("bad key"));
}

void foreign_keys_and_tags_are_told_apart()
{
    const BrokerConfig config = config_with_key();
    const Bytes good = seal(config, from_hex(COMMAND_HEX), command_topic());
    Bytes foreign_id = good;
    foreign_id[1] = 2;
    CHECK_EQ(accept(config, command_topic(), foreign_id).reason, std::string("bad key"));
    BrokerConfig other = config;
    other.keys.front().key = from_hex("ffffffffffffffffffffffffffffffff");
    CHECK_EQ(accept(other, command_topic(), good).reason, std::string("bad tag"));
    Bytes flipped = good;
    flipped[40] ^= 1;
    CHECK_EQ(accept(config, command_topic(), flipped).reason, std::string("bad tag"));
}

void an_envelope_moved_to_another_topic_is_a_bad_tag()
{
    const BrokerConfig config = config_with_key();
    const Bytes good = seal(config, from_hex(COMMAND_HEX), command_topic());
    const std::string other_sender = topic_for("command", SERIAL, "/from/00000000000003EA");
    CHECK_EQ(accept(config, other_sender, good).reason, std::string("bad tag"));
    // the hierarchy path is not part of the binding: a different prefix still opens
    CHECK(accept(config, "mesh-a/command/to/" + std::string(SERIAL) + FROM, good).ok);
}

void shapes_that_are_neither_plain_nor_envelope_are_bad_frames()
{
    const BrokerConfig config = config_with_key();
    for (const std::size_t size : {std::size_t(0), std::size_t(1), std::size_t(53), std::size_t(55)})
    {
        Bytes data(size, 0x07);
        CHECK_EQ(accept(config, command_topic(), data).reason, std::string("bad frame"));
    }
    Bytes odd_flag(100, 0x07);
    CHECK_EQ(accept(config, command_topic(), odd_flag).reason, std::string("bad frame"));
    Bytes too_short = seal(config, from_hex(COMMAND_HEX), command_topic());
    too_short.resize(53);
    CHECK_EQ(accept(config, command_topic(), too_short).reason, std::string("bad frame"));
    CHECK_EQ(accept(config, "command", Bytes(54, 1)).reason, std::string("bad frame"));
}

void a_sealed_frame_must_still_be_a_command_for_this_device()
{
    const BrokerConfig config = config_with_key();
    Bytes frame = from_hex(COMMAND_HEX);
    Bytes telemetry = frame;
    telemetry[1] = 0;
    CHECK_EQ(accept(config, command_topic(), seal(config, telemetry, command_topic())).reason,
             std::string("bad frame"));
    Bytes version_two = frame;
    version_two[0] = 2;
    CHECK_EQ(accept(config, command_topic(), seal(config, version_two, command_topic())).reason,
             std::string("bad frame"));
    Bytes unknown_type = frame;
    unknown_type[1] = 2;
    CHECK_EQ(accept(config, command_topic(), seal(config, unknown_type, command_topic())).reason,
             std::string("bad frame"));
    Bytes elsewhere = frame;
    elsewhere[29] ^= 1;
    CHECK_EQ(accept(config, command_topic(), seal(config, elsewhere, command_topic())).reason,
             std::string("wrong destination serial"));
    const Bytes short_payload(53, 0);
    CHECK_EQ(accept(config, command_topic(), seal(config, short_payload, command_topic())).reason,
             std::string("bad frame"));
}

void only_the_command_topic_of_this_serial_is_taken()
{
    const BrokerConfig config = config_with_key();
    const Bytes frame = from_hex(COMMAND_HEX);
    const std::string other_serial = topic_for("command", "000000007A831205");
    CHECK_EQ(accept(config, other_serial, seal(config, frame, other_serial)).reason,
             std::string("wrong destination serial"));
    const std::string telemetry = topic_for("telemetry", SERIAL);
    CHECK_EQ(accept(config, telemetry, seal(config, frame, telemetry)).reason, std::string("bad frame"));
    BrokerConfig no_serial = config;
    no_serial.serial.clear();
    CHECK_EQ(accept(no_serial, command_topic(), seal(config, frame, command_topic())).reason,
             std::string("wrong destination serial"));
}

void unsealed_frames_go_up_unchanged()
{
    const Bytes frame = from_hex(COMMAND_HEX);
    Bytes payload;
    CHECK(protect_frame(config_with_key(false), command_topic(), frame.data(), payload));
    CHECK(payload == frame);
}

void sealed_frames_open_with_the_same_key_and_topic()
{
    const BrokerConfig config = config_with_key();
    const Bytes frame = from_hex(COMMAND_HEX);
    Bytes first;
    Bytes second;
    CHECK(protect_frame(config, command_topic(), frame.data(), first));
    CHECK(protect_frame(config, command_topic(), frame.data(), second));
    CHECK_EQ(first.size(), ENVELOPE_LMASH_SIZE);
    CHECK_EQ(int(first[0]), 3);
    CHECK(first != second);
    CHECK(accept(config, command_topic(), first).ok);
    const std::string other = topic_for("command", SERIAL, "/from/00000000000003EA");
    CHECK(!accept(config, other, first).ok);
}

void first_key_seals_and_every_key_opens()
{
    BrokerConfig config = config_with_key();
    EnvelopeKey second;
    second.id = 77;
    second.profile = EnvelopeProfile::ChaCha20Poly1305;
    second.key = from_hex(std::string(KEY_HEX) + KEY_HEX);
    config.keys.push_back(second);
    const Bytes frame = from_hex(COMMAND_HEX);
    Bytes payload;
    CHECK(protect_frame(config, command_topic(), frame.data(), payload));
    CHECK_EQ(int(payload[1]), 1);
    BrokerConfig only_second = config;
    only_second.keys.erase(only_second.keys.begin());
    CHECK_EQ(accept(only_second, command_topic(), payload).reason, std::string("bad key"));
    Bytes by_second;
    const std::string tail = envelope_topic_tail(command_topic());
    CHECK(envelope_seal_random(second, frame.data(), frame.size(), tail, by_second));
    CHECK(accept(config, command_topic(), by_second).ok);
}

void a_topic_without_a_tail_cannot_be_sealed_for()
{
    const Bytes frame = from_hex(COMMAND_HEX);
    Bytes payload(3, 1);
    CHECK(!protect_frame(config_with_key(), "mesh-a/command", frame.data(), payload));
    // without keys the topic does not matter
    CHECK(protect_frame(config_with_key(false), "mesh-a/command", frame.data(), payload));
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"sealed_command_is_accepted", sealed_command_is_accepted},
        {"envelope_flag_one_is_accepted_too", envelope_flag_one_is_accepted_too},
        {"the_vector_envelope_is_accepted", the_vector_envelope_is_accepted},
        {"plain_command_needs_a_config_without_keys", plain_command_needs_a_config_without_keys},
        {"an_envelope_without_any_key_is_a_bad_key", an_envelope_without_any_key_is_a_bad_key},
        {"foreign_keys_and_tags_are_told_apart", foreign_keys_and_tags_are_told_apart},
        {"an_envelope_moved_to_another_topic_is_a_bad_tag", an_envelope_moved_to_another_topic_is_a_bad_tag},
        {"shapes_that_are_neither_plain_nor_envelope_are_bad_frames",
         shapes_that_are_neither_plain_nor_envelope_are_bad_frames},
        {"a_sealed_frame_must_still_be_a_command_for_this_device",
         a_sealed_frame_must_still_be_a_command_for_this_device},
        {"only_the_command_topic_of_this_serial_is_taken", only_the_command_topic_of_this_serial_is_taken},
        {"unsealed_frames_go_up_unchanged", unsealed_frames_go_up_unchanged},
        {"sealed_frames_open_with_the_same_key_and_topic", sealed_frames_open_with_the_same_key_and_topic},
        {"first_key_seals_and_every_key_opens", first_key_seals_and_every_key_opens},
        {"a_topic_without_a_tail_cannot_be_sealed_for", a_topic_without_a_tail_cannot_be_sealed_for},
    };
    return ut::run(cases);
}
