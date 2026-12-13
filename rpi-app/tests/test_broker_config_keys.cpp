// The command-reception keys of edge.conf: `serial=` and the repeatable `key=<keyId>:<profile>:<hex>`,
// the config-message keys `admin=` and `state=` (broker_config.hpp), and the subscription filters derived
// from topic_root. Pure functions.
#include "../broker_config.hpp"
#include "ut.hpp"

#include <sstream>
#include <string>

namespace
{
const std::string REQUIRED = "host=h\ncafile=c\ntopic_root=mesh-a/7F10/21A0\n";
const std::string KEY16 = "000102030405060708090a0b0c0d0e0f";
const std::string KEY32 = KEY16 + KEY16;

bool parse(const std::string& text, BrokerConfig& config, std::string& error)
{
    std::istringstream stream(text);
    return parse_broker_config(stream, config, error);
}

// REQUIRED plus one extra line; the outcome and the message.
bool parse_line(const std::string& line, BrokerConfig& config, std::string& error)
{
    return parse(REQUIRED + line + "\n", config, error);
}

void absent_keys_leave_command_reception_off()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse(REQUIRED, config, error));
    CHECK(config.serial.empty());
    CHECK(config.keys.empty());
}

void serial_is_sixteen_hex_digits_and_stored_upper_case()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse_line("serial=0000000019aa0221", config, error));
    CHECK_EQ(config.serial, std::string("0000000019AA0221"));
    CHECK(parse_line("serial = FFFFFFFFFFFFFFFF", config, error));
    CHECK_EQ(config.serial, std::string("FFFFFFFFFFFFFFFF"));
}

void serial_of_another_shape_is_refused()
{
    const char* bad[] = {"",
                         "1",
                         "000000019AA0221",
                         "00000000019AA0221",
                         "000000000G9AA0221",
                         "0x000000019AA0221",
                         "0000000019AA022G"};
    for (const char* value : bad)
    {
        BrokerConfig config;
        std::string error;
        CHECK(!parse_line(std::string("serial=") + value, config, error));
        CHECK_EQ(error, std::string("line 4: serial: expected 16 hex digits"));
    }
}

void keys_of_all_profiles_are_parsed()
{
    BrokerConfig config;
    std::string error;
    const std::string text = REQUIRED + "key=1:AES-128-GCM:" + KEY16 + "\nkey=2:AES-256-GCM:" + KEY32 +
                             "\nkey = 18446744073709551615:ChaCha20-Poly1305:" + KEY32 + "\n";
    CHECK(parse(text, config, error));
    CHECK_EQ(config.keys.size(), std::size_t(3));
    CHECK_EQ(config.keys[0].id, uint64_t(1));
    CHECK(config.keys[0].profile == EnvelopeProfile::Aes128Gcm);
    CHECK_EQ(config.keys[0].key.size(), std::size_t(16));
    CHECK_EQ(int(config.keys[0].key[15]), 0x0F);
    CHECK(config.keys[1].profile == EnvelopeProfile::Aes256Gcm);
    CHECK_EQ(config.keys[1].key.size(), std::size_t(32));
    CHECK_EQ(config.keys[2].id, UINT64_MAX);
    CHECK(config.keys[2].profile == EnvelopeProfile::ChaCha20Poly1305);
}

void key_hex_may_be_upper_case()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse_line("key=5:AES-128-GCM:0A0B0C0D0E0F10111213141516171819", config, error));
    CHECK_EQ(int(config.keys[0].key[0]), 0x0A);
    CHECK_EQ(int(config.keys[0].key[15]), 0x19);
}

void malformed_keys_are_refused_without_echoing_the_secret()
{
    const std::string wrong_size_for_128 = "key=1:AES-128-GCM:" + KEY32;
    const std::string wrong_size_for_256 = "key=1:AES-256-GCM:" + KEY16;
    const std::string wrong_size_for_chacha = "key=1:ChaCha20-Poly1305:" + KEY16;
    const std::string not_hex = "key=1:AES-128-GCM:zz0102030405060708090a0b0c0d0e0f";
    const std::string odd_hex = "key=1:AES-128-GCM:" + KEY16.substr(1);
    const std::string empty_hex = "key=1:AES-128-GCM:";
    const std::string unknown_profile = "key=1:AES-128-CBC:" + KEY16;
    const std::string lower_profile = "key=1:aes-128-gcm:" + KEY16;
    const std::string no_id = "key=:AES-128-GCM:" + KEY16;
    const std::string text_id = "key=a:AES-128-GCM:" + KEY16;
    const std::string signed_id = "key=-1:AES-128-GCM:" + KEY16;
    const std::string huge_id = "key=18446744073709551616:AES-128-GCM:" + KEY16;
    const std::string long_id = "key=000000000000000000001:AES-128-GCM:" + KEY16;
    const std::string two_parts = "key=1:" + KEY16;
    const std::string one_part = "key=" + KEY16;
    const std::string four_parts = "key=1:AES-128-GCM:" + KEY16 + ":x";
    const std::string empty = "key=";
    for (const std::string* line : {&wrong_size_for_128,
                                    &wrong_size_for_256,
                                    &wrong_size_for_chacha,
                                    &not_hex,
                                    &odd_hex,
                                    &empty_hex,
                                    &unknown_profile,
                                    &lower_profile,
                                    &no_id,
                                    &text_id,
                                    &signed_id,
                                    &huge_id,
                                    &long_id,
                                    &two_parts,
                                    &one_part,
                                    &four_parts,
                                    &empty})
    {
        BrokerConfig config;
        std::string error;
        CHECK(!parse_line(*line, config, error));
        CHECK(error.rfind("line 4: key: ", 0) == 0);
        CHECK(error.find(KEY16) == std::string::npos);
        CHECK(error.find(KEY16.substr(2)) == std::string::npos);
        CHECK(config.keys.empty());
        if (!error.empty() && error.rfind("line 4: key: ", 0) != 0)
        {
            std::fprintf(stderr, "  for %s\n", line->c_str());
        }
    }
}

void error_texts_name_the_problem()
{
    BrokerConfig config;
    std::string error;
    CHECK(!parse_line("key=1:AES-128-CBC:" + KEY16, config, error));
    CHECK_EQ(error, std::string("line 4: key: unknown profile 'AES-128-CBC'"));
    CHECK(!parse_line("key=1:AES-256-GCM:" + KEY16, config, error));
    CHECK_EQ(error, std::string("line 4: key: AES-256-GCM needs 64 hex digits"));
    CHECK(!parse_line("key=1:AES-128-GCM:" + KEY32, config, error));
    CHECK_EQ(error, std::string("line 4: key: AES-128-GCM needs 32 hex digits"));
    CHECK(!parse_line("key=x:AES-128-GCM:" + KEY16, config, error));
    CHECK_EQ(error, std::string("line 4: key: keyId must be a decimal number below 2^64"));
    CHECK(!parse_line("key=1:" + KEY16, config, error));
    CHECK_EQ(error, std::string("line 4: key: expected <keyId>:<profile>:<hex>"));
}

void a_key_id_can_be_used_once()
{
    BrokerConfig config;
    std::string error;
    const std::string text = REQUIRED + "key=7:AES-128-GCM:" + KEY16 + "\nkey=7:AES-256-GCM:" + KEY32 + "\n";
    CHECK(!parse(text, config, error));
    CHECK_EQ(error, std::string("line 5: key: duplicate keyId 7"));
}

void at_most_eight_keys()
{
    BrokerConfig config;
    std::string error;
    std::string text = REQUIRED;
    for (int id = 1; id <= 8; ++id)
    {
        text += "key=" + std::to_string(id) + ":AES-128-GCM:" + KEY16 + "\n";
    }
    CHECK(parse(text, config, error));
    CHECK_EQ(config.keys.size(), MAX_ENVELOPE_KEYS);
    text += "key=9:AES-128-GCM:" + KEY16 + "\n";
    CHECK(!parse(text, config, error));
    CHECK_EQ(error, std::string("line 12: key: at most 8 keys"));
}

void parsing_again_starts_from_no_keys()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse_line("key=1:AES-128-GCM:" + KEY16, config, error));
    CHECK_EQ(config.keys.size(), std::size_t(1));
    CHECK(parse(REQUIRED, config, error));
    CHECK(config.keys.empty());
}

void unknown_keys_are_still_errors()
{
    BrokerConfig config;
    std::string error;
    CHECK(!parse_line("keys=1", config, error));
    CHECK_EQ(error, std::string("line 4: unknown key 'keys'"));
    CHECK(!parse_line("Serial=0000000019AA0221", config, error));
    CHECK_EQ(error, std::string("line 4: unknown key 'Serial'"));
    CHECK(!parse_line("subscribe_topic=a/b", config, error));
}

void absent_admin_and_state_leave_them_empty()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse(REQUIRED, config, error));
    CHECK(config.admins.empty());
    CHECK(config.state_path.empty());
}

void admins_are_repeatable_sixteen_hex_digits_stored_upper_case()
{
    BrokerConfig config;
    std::string error;
    const std::string lines = "admin=000000007A831204\nadmin = 0000000000000007\nadmin=00000000000000ab";
    CHECK(parse_line(lines, config, error));
    CHECK_EQ(config.admins.size(), std::size_t(3));
    CHECK_EQ(config.admins[0], std::string("000000007A831204"));
    CHECK_EQ(config.admins[1], std::string("0000000000000007"));
    CHECK_EQ(config.admins[2], std::string("00000000000000AB"));
}

void admin_of_another_shape_is_refused()
{
    const char* bad[] = {
        "", "1", "000000007A83120", "0000000007A831204", "000000007A83120G", "0x0000007A831204"};
    for (const char* value : bad)
    {
        BrokerConfig config;
        std::string error;
        CHECK(!parse_line(std::string("admin=") + value, config, error));
        CHECK_EQ(error, std::string("line 4: admin: expected 16 hex digits"));
    }
}

void an_admin_can_be_listed_once()
{
    BrokerConfig config;
    std::string error;
    CHECK(!parse_line("admin=0000000000000007\nadmin=0000000000000007", config, error));
    CHECK_EQ(error, std::string("line 5: admin: duplicate 0000000000000007"));
    CHECK(!parse_line("admin=00000000000000ab\nadmin=00000000000000AB", config, error));
    CHECK_EQ(error, std::string("line 5: admin: duplicate 00000000000000AB"));
}

void at_most_eight_admins()
{
    BrokerConfig config;
    std::string error;
    std::string text = REQUIRED;
    for (int n = 1; n <= 8; ++n)
    {
        text += "admin=" + std::string(15, '0') + std::to_string(n) + "\n";
    }
    CHECK(parse(text, config, error));
    CHECK_EQ(config.admins.size(), MAX_ADMINS);
    text += "admin=" + std::string(15, '0') + "9\n";
    CHECK(!parse(text, config, error));
    CHECK_EQ(error, std::string("line 12: admin: at most 8 admins"));
}

void state_is_a_non_empty_path()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse_line("state = /var/lib/edge/config-state.json", config, error));
    CHECK_EQ(config.state_path, std::string("/var/lib/edge/config-state.json"));
    CHECK(!parse_line("state=", config, error));
    CHECK_EQ(error, std::string("line 4: state: expected a file path"));
}

void parsing_again_starts_from_no_admins_and_no_state()
{
    BrokerConfig config;
    std::string error;
    CHECK(parse_line("admin=0000000000000007\nstate=/tmp/s.json", config, error));
    CHECK_EQ(config.admins.size(), std::size_t(1));
    CHECK(parse(REQUIRED, config, error));
    CHECK(config.admins.empty());
    CHECK(config.state_path.empty());
}

void filters_cover_every_prefix_of_the_root()
{
    const auto filters = command_subscriptions("mesh-a/7F10/21A0", "0000000019AA0221");
    CHECK_EQ(filters.size(), std::size_t(3));
    CHECK_EQ(filters[0], std::string("mesh-a/command/to/0000000019AA0221/from/+"));
    CHECK_EQ(filters[1], std::string("mesh-a/7F10/command/to/0000000019AA0221/from/+"));
    CHECK_EQ(filters[2], std::string("mesh-a/7F10/21A0/command/to/0000000019AA0221/from/+"));
}

void filters_of_odd_roots()
{
    CHECK_EQ(command_subscriptions("mesh-a", "S").size(), std::size_t(1));
    CHECK_EQ(command_subscriptions("mesh-a", "S")[0], std::string("mesh-a/command/to/S/from/+"));
    const auto slashes = command_subscriptions("/mesh-a//7F10/", "S");
    CHECK_EQ(slashes.size(), std::size_t(2));
    CHECK_EQ(slashes[1], std::string("mesh-a/7F10/command/to/S/from/+"));
    CHECK(command_subscriptions("", "S").empty());
    CHECK(command_subscriptions("///", "S").empty());
}

void filters_never_cross_the_serial_or_the_wildcard_rules()
{
    for (const std::string& filter : command_subscriptions("a/b/c/d", "0000000019AA0221"))
    {
        CHECK(filter.find('#') == std::string::npos);
        CHECK(filter.find('+') == filter.size() - 1);
        CHECK(filter.find("/command/to/0000000019AA0221/from/") != std::string::npos);
    }
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"absent_keys_leave_command_reception_off", absent_keys_leave_command_reception_off},
        {"serial_is_sixteen_hex_digits_and_stored_upper_case",
         serial_is_sixteen_hex_digits_and_stored_upper_case},
        {"serial_of_another_shape_is_refused", serial_of_another_shape_is_refused},
        {"keys_of_all_profiles_are_parsed", keys_of_all_profiles_are_parsed},
        {"key_hex_may_be_upper_case", key_hex_may_be_upper_case},
        {"malformed_keys_are_refused_without_echoing_the_secret",
         malformed_keys_are_refused_without_echoing_the_secret},
        {"error_texts_name_the_problem", error_texts_name_the_problem},
        {"a_key_id_can_be_used_once", a_key_id_can_be_used_once},
        {"at_most_eight_keys", at_most_eight_keys},
        {"parsing_again_starts_from_no_keys", parsing_again_starts_from_no_keys},
        {"unknown_keys_are_still_errors", unknown_keys_are_still_errors},
        {"absent_admin_and_state_leave_them_empty", absent_admin_and_state_leave_them_empty},
        {"admins_are_repeatable_sixteen_hex_digits_stored_upper_case",
         admins_are_repeatable_sixteen_hex_digits_stored_upper_case},
        {"admin_of_another_shape_is_refused", admin_of_another_shape_is_refused},
        {"an_admin_can_be_listed_once", an_admin_can_be_listed_once},
        {"at_most_eight_admins", at_most_eight_admins},
        {"state_is_a_non_empty_path", state_is_a_non_empty_path},
        {"parsing_again_starts_from_no_admins_and_no_state",
         parsing_again_starts_from_no_admins_and_no_state},
        {"filters_cover_every_prefix_of_the_root", filters_cover_every_prefix_of_the_root},
        {"filters_of_odd_roots", filters_of_odd_roots},
        {"filters_never_cross_the_serial_or_the_wildcard_rules",
         filters_never_cross_the_serial_or_the_wildcard_rules},
    };
    return ut::run(cases);
}
