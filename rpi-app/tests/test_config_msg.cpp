// The config message (K-4, config_msg.hpp): rules 1-7 of protocol/spec/config-v1.md on small hand-built
// requests, the topics, and the state file. The shared vectors run through `edge --bench-config`
// (ctest edge_config_vectors). Pure functions apart from the temp state file.
#include "../config_msg.hpp"
#include "ut.hpp"

#include <unistd.h>

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr uint64_t DEVICE = 0x0000000019AA0221ULL; // 430572065
constexpr uint64_t ADMIN = 0x000000007A831204ULL;  // 2055410180
const std::string DEVICE_HEX = "0000000019AA0221";
const std::string ADMIN_HEX = "000000007A831204";
const std::string ID = "3f2b8c1e-6d4a-4b7e-9a10-5c2d7e8f9a01";

// A valid `config` object for DEVICE with sensors.period as given.
std::string config_body(const std::string& period = "30")
{
    return "{\"deviceSerial\":430572065,\"userId\":1001,\"defaultDst\":2055410180,"
           "\"sensors\":{\"temp\":true,\"pulse\":true,\"press\":true,\"gnss\":true,\"imu\":false,"
           "\"period\":" +
           period +
           "},"
           "\"lora\":{\"enable\":true,\"freq\":868,\"sf\":9,\"bw\":125,\"txPwr\":14},"
           "\"wifi\":{\"enable\":true,\"ssid\":\"mesh-a\"},"
           "\"lte\":{\"enable\":false,\"apn\":\"\"},"
           "\"mqtt\":{\"broker\":\"ssl://10.0.2.2:8883\",\"root\":\"mesh-a\",\"path\":\"7F10/21A0\"}}";
}

std::string request(long long version,
                    const std::string& config = config_body(),
                    const std::string& from = ADMIN_HEX,
                    const std::string& to = DEVICE_HEX)
{
    return "{\"id\":\"" + ID + "\",\"from\":\"" + from + "\",\"to\":\"" + to +
           "\",\"op\":\"config\",\"version\":" + std::to_string(version) + ",\"config\":" + config + "}";
}

// `text` with the first `from` replaced by `to`; a missing `from` is a mistake in the test.
std::string with(std::string text, const std::string& from, const std::string& to)
{
    const auto at = text.find(from);
    CHECK(at != std::string::npos);
    if (at != std::string::npos)
    {
        text.replace(at, from.size(), to);
    }
    return text;
}

// A device at some applied version with a storage that can be made to fail.
struct Device
{
    explicit Device(uint32_t version = 3) { state.applied_version = version; }

    ConfigOutcome handle(const std::string& raw, const std::vector<uint64_t>& admins = {ADMIN})
    {
        return handle_config(DEVICE,
                             admins,
                             state,
                             raw,
                             [this](uint32_t version, const std::string& config_json)
                             {
                                 if (!storage_ok)
                                 {
                                     return false;
                                 }
                                 ++saves;
                                 saved_version = version;
                                 saved_json = config_json;
                                 return true;
                             });
    }

    ConfigState state;
    bool storage_ok {true};
    int saves {0};
    uint32_t saved_version {0};
    std::string saved_json;
};

// The reply is exactly {"id":...,"status":...,"version":...[,"error":...]}.
bool replied(const ConfigOutcome& outcome,
             const std::string& status,
             long long version,
             const std::string& error)
{
    if (!outcome.reply)
    {
        return false;
    }
    std::string expected =
        "{\"id\":\"" + ID + "\",\"status\":\"" + status + "\",\"version\":" + std::to_string(version);
    if (!error.empty())
    {
        expected += ",\"error\":\"" + error + "\"";
    }
    expected += "}";
    if (*outcome.reply != expected)
    {
        std::fprintf(stderr, "  reply %s\n  wanted %s\n", outcome.reply->c_str(), expected.c_str());
    }
    return *outcome.reply == expected;
}

bool applied(const ConfigOutcome& outcome, long long version)
{
    return replied(outcome, "APPLIED", version, "");
}

bool rejected(const ConfigOutcome& outcome, const std::string& error, long long version)
{
    return replied(outcome, "ERROR", version, error);
}

void a_new_version_is_applied_and_saved()
{
    Device device(3);
    const ConfigOutcome outcome = device.handle(request(4));
    CHECK(applied(outcome, 4));
    CHECK(outcome.changed);
    CHECK_EQ(outcome.log, std::string("applied version 4"));
    CHECK_EQ(outcome.client, ADMIN_HEX);
    CHECK_EQ(device.state.applied_version, uint32_t(4));
    CHECK_EQ(device.saves, 1);
    CHECK_EQ(device.saved_version, uint32_t(4));
    CHECK_EQ(device.saved_json, device.state.config_json);
    CHECK(device.state.config_json.find("\"period\":30") != std::string::npos);
    CHECK(device.state.config_json.find("\"lora\":{\"enable\":true,\"freq\":868") != std::string::npos);
}

void the_first_version_can_follow_an_empty_state()
{
    Device device(0);
    CHECK(applied(device.handle(request(1)), 1));
    CHECK_EQ(device.state.applied_version, uint32_t(1));
    Device top(0);
    CHECK(applied(top.handle(request(4294967295LL)), 4294967295LL));
    CHECK_EQ(top.state.applied_version, uint32_t(4294967295U));
}

void a_repeated_version_is_applied_again_and_changes_nothing()
{
    Device device(4);
    device.state.config_json = "{\"kept\":1}";
    const ConfigOutcome outcome = device.handle(request(4, config_body("60")));
    CHECK(applied(outcome, 4));
    CHECK(!outcome.changed);
    CHECK_EQ(device.saves, 0);
    CHECK_EQ(device.state.config_json, std::string("{\"kept\":1}"));
}

void an_older_version_conflicts()
{
    Device device(3);
    const ConfigOutcome outcome = device.handle(request(2));
    CHECK(rejected(outcome, "VERSION_CONFLICT", 3));
    CHECK(!outcome.changed);
    CHECK_EQ(outcome.log, std::string("rejected: VERSION_CONFLICT"));
    CHECK_EQ(device.saves, 0);
    CHECK_EQ(device.state.applied_version, uint32_t(3));
}

void a_stranger_or_another_device_is_denied()
{
    Device device(3);
    CHECK(rejected(device.handle(request(4, config_body(), "0000000000000007")), "DENIED", 3));
    CHECK(rejected(device.handle(request(4, config_body(), ADMIN_HEX, "0000000000000008")), "DENIED", 3));
    CHECK(rejected(device.handle(request(4), {}), "DENIED", 3));
    CHECK(rejected(device.handle(request(4), {ADMIN + 1}), "DENIED", 3));
    CHECK_EQ(device.saves, 0);
    CHECK_EQ(device.state.applied_version, uint32_t(3));
}

void any_listed_admin_may_send()
{
    Device device(3);
    CHECK(applied(device.handle(request(4), {7, ADMIN, 9}), 4));
}

void addresses_must_be_sixteen_upper_case_hex_digits()
{
    Device device(3);
    CHECK(rejected(device.handle(request(4, config_body(), "000000007a831204")), "DENIED", 3));
    CHECK(rejected(device.handle(request(4, config_body(), ADMIN_HEX, "0000000019aa0221")), "DENIED", 3));
    CHECK(rejected(device.handle(request(4, config_body(), "7A831204")), "DENIED", 3));
    CHECK(rejected(
        device.handle(with(request(4), "\"to\":\"0000000019AA0221\"", "\"to\":430572065")), "DENIED", 3));
}

void denied_is_decided_before_the_version_and_the_config()
{
    Device device(3);
    CHECK(rejected(device.handle(request(2, config_body("4"), "0000000000000007")), "DENIED", 3));
}

void the_version_is_decided_before_the_config()
{
    Device device(3);
    CHECK(rejected(device.handle(request(2, config_body("4"))), "VERSION_CONFLICT", 3));
    CHECK(applied(device.handle(request(3, config_body("4"))), 3));
}

void a_storage_failure_is_reported_and_changes_nothing()
{
    Device device(3);
    device.storage_ok = false;
    const ConfigOutcome outcome = device.handle(request(4));
    CHECK(rejected(outcome, "STORAGE_ERROR", 3));
    CHECK(!outcome.changed);
    CHECK_EQ(device.state.applied_version, uint32_t(3));
    CHECK(device.state.config_json.empty());
    device.storage_ok = true;
    CHECK(applied(device.handle(request(4)), 4));
}

void bad_values_and_keys_are_invalid_and_apply_nothing()
{
    const std::string x33(33, 'x');
    const std::string x65(65, 'x');
    const std::string x129(129, 'x');
    const std::vector<std::pair<std::string, std::string>> edits = {
        {"\"period\":30", "\"period\":4"},
        {"\"period\":30", "\"period\":301"},
        {"\"period\":30", "\"period\":30.0"},
        {"\"period\":30", "\"period\":\"30\""},
        {"\"sf\":9", "\"sf\":6"},
        {"\"sf\":9", "\"sf\":13"},
        {"\"bw\":125", "\"bw\":100"},
        {"\"bw\":125", "\"bw\":\"125\""},
        {"\"imu\":false", "\"imu\":0"},
        {"\"enable\":true,\"freq\"", "\"enable\":1,\"freq\""},
        {"\"userId\":1001", "\"userId\":true"},
        {"\"userId\":1001", "\"userId\":1001.5"},
        {"\"freq\":868", "\"freq\":\"868\""},
        {"\"deviceSerial\":430572065", "\"deviceSerial\":430572066"},
        {"\"deviceSerial\":430572065", "\"deviceSerial\":\"0000000019AA0221\""},
        {"\"ssid\":\"mesh-a\"", "\"ssid\":\"" + x33 + "\""},
        {"\"apn\":\"\"", "\"apn\":\"" + x65 + "\""},
        {"\"broker\":\"ssl://10.0.2.2:8883\"", "\"broker\":\"" + x129 + "\""},
        {"\"path\":\"7F10/21A0\"", "\"path\":5"},
        {"\"mqtt\":{", "\"mqtt\":{\"extra\":1,"},
        {"\"lte\":{\"enable\":false,\"apn\":\"\"}", "\"lte\":{\"enable\":false}"},
        {"\"lte\":{\"enable\":false,\"apn\":\"\"}", "\"lte\":null"},
        {",\"userId\":1001", ""},
        {"{\"deviceSerial\"", "{\"extra\":null,\"deviceSerial\""},
    };
    for (const auto& edit : edits)
    {
        Device device(3);
        const ConfigOutcome outcome = device.handle(request(4, with(config_body(), edit.first, edit.second)));
        CHECK(rejected(outcome, "INVALID", 3));
        CHECK(!outcome.changed);
        CHECK_EQ(device.saves, 0);
        CHECK_EQ(device.state.applied_version, uint32_t(3));
        if (!rejected(outcome, "INVALID", 3))
        {
            std::fprintf(stderr, "  for edit %s -> %s\n", edit.first.c_str(), edit.second.c_str());
        }
    }
}

void values_on_the_edge_of_their_range_are_applied()
{
    std::string four_byte_letters;
    for (int i = 0; i < 8; ++i)
    {
        four_byte_letters += "\xF0\x9F\x98\x80";
    }
    std::string two_byte_letters;
    for (int i = 0; i < 16; ++i)
    {
        two_byte_letters += "\xC3\xA9";
    }
    const std::vector<std::pair<std::string, std::string>> edits = {
        {"\"period\":30", "\"period\":5"},
        {"\"period\":30", "\"period\":300"},
        {"\"sf\":9", "\"sf\":7"},
        {"\"sf\":9", "\"sf\":12"},
        {"\"bw\":125", "\"bw\":250"},
        {"\"bw\":125", "\"bw\":500"},
        {"\"txPwr\":14", "\"txPwr\":-3"},
        {"\"ssid\":\"mesh-a\"", "\"ssid\":\"" + std::string(32, 'x') + "\""},
        {"\"ssid\":\"mesh-a\"", "\"ssid\":\"" + two_byte_letters + "\""},
        {"\"ssid\":\"mesh-a\"", "\"ssid\":\"" + four_byte_letters + "\""},
        {"\"apn\":\"\"", "\"apn\":\"" + std::string(64, 'x') + "\""},
        {"\"root\":\"mesh-a\"", "\"root\":\"" + std::string(128, 'x') + "\""},
    };
    for (const auto& edit : edits)
    {
        Device device(3);
        const ConfigOutcome outcome = device.handle(request(4, with(config_body(), edit.first, edit.second)));
        CHECK(applied(outcome, 4));
        if (!outcome.changed)
        {
            std::fprintf(stderr, "  for edit %s -> %s\n", edit.first.c_str(), edit.second.c_str());
        }
    }
    // 32 characters but 33 bytes: the limit counts bytes.
    const std::string over_in_bytes = std::string(31, 'x') + "\xC3\xA9";
    Device too_wide(3);
    const std::string wide = with(config_body(), "\"ssid\":\"mesh-a\"", "\"ssid\":\"" + over_in_bytes + "\"");
    CHECK(rejected(too_wide.handle(request(4, wide)), "INVALID", 3));
}

void a_message_that_is_not_a_request_gets_no_reply()
{
    const std::string whole = request(4);
    const std::vector<std::string> silent = {
        "",
        "{",
        "[]",
        "null",
        "42",
        "\"text\"",
        "{}",
        whole + "x",
        whole + whole,
        whole.substr(0, whole.size() - 1),
        with(whole, "\"id\":\"" + ID + "\",", ""),
        with(whole, "\"from\":\"" + ADMIN_HEX + "\",", ""),
        with(whole, "\"to\":\"" + DEVICE_HEX + "\",", ""),
        with(whole, "\"op\":\"config\",", ""),
        with(whole, "\"version\":4,", ""),
        with(whole, ",\"config\":" + config_body(), ""),
        with(whole, "\"version\":4", "\"version\":0"),
        with(whole, "\"version\":4", "\"version\":-1"),
        with(whole, "\"version\":4", "\"version\":4294967296"),
        with(whole, "\"version\":4", "\"version\":4.0"),
        with(whole, "\"version\":4", "\"version\":true"),
        with(whole, "\"version\":4", "\"version\":\"4\""),
        with(whole, "\"version\":4", "\"version\":null"),
        with(whole, "\"ssid\":\"mesh-a\"", "\"ssid\":\"a\xFF\""),
        with(whole, "\"ssid\":\"mesh-a\"", "\"ssid\":\"" + std::string(1100, 'x') + "\""),
    };
    for (const std::string& raw : silent)
    {
        Device device(3);
        const ConfigOutcome outcome = device.handle(raw);
        CHECK(!outcome.reply);
        CHECK(!outcome.changed);
        CHECK(outcome.log.rfind("ignored: ", 0) == 0);
        CHECK_EQ(device.saves, 0);
        CHECK_EQ(device.state.applied_version, uint32_t(3));
        if (outcome.reply)
        {
            std::fprintf(stderr, "  replied to %.60s\n", raw.c_str());
        }
    }
}

void a_message_of_exactly_1024_bytes_is_read_and_one_more_byte_is_not()
{
    const std::string base = request(4, config_body());
    const std::string pad(CONFIG_MAX_BYTES - base.size() + 1, ' ');
    // The padding sits after the closing brace: white space there is allowed.
    Device fits(3);
    CHECK_EQ((base + pad.substr(1)).size(), CONFIG_MAX_BYTES);
    CHECK(applied(fits.handle(base + pad.substr(1)), 4));
    Device over(3);
    CHECK(!over.handle(base + pad).reply);
}

void white_space_around_the_message_is_fine()
{
    Device device(3);
    CHECK(applied(device.handle(" \n" + request(4) + "\r\n"), 4));
}

void the_reply_echoes_the_id_it_was_given()
{
    Device device(3);
    const ConfigOutcome outcome =
        device.handle(with(request(4), "\"id\":\"" + ID + "\"", "\"id\":\"req-1\""));
    CHECK(outcome.reply.has_value());
    CHECK_EQ(outcome.reply.value_or(""),
             std::string("{\"id\":\"req-1\",\"status\":\"APPLIED\",\"version\":4}"));
}

void parse_serial_takes_only_upper_case_hex()
{
    uint64_t serial = 0;
    CHECK(config_parse_serial("0000000019AA0221", serial));
    CHECK_EQ(serial, DEVICE);
    CHECK(config_parse_serial("FFFFFFFFFFFFFFFF", serial));
    CHECK_EQ(serial, UINT64_MAX);
    CHECK(!config_parse_serial("0000000019aa0221", serial));
    CHECK(!config_parse_serial("19AA0221", serial));
    CHECK(!config_parse_serial("00000000019AA0221", serial));
    CHECK(!config_parse_serial("000000000G9AA0221", serial));
    CHECK(!config_parse_serial("", serial));
}

void the_reply_goes_to_the_sender_with_the_device_in_from()
{
    const std::string request_topic = "mesh-a/7F10/21A0/config/to/0000000019AA0221/from/000000007A831204";
    CHECK_EQ(config_reply_topic(request_topic, ADMIN_HEX, DEVICE_HEX),
             std::string("mesh-a/7F10/21A0/config/to/000000007A831204/from/0000000019AA0221"));
    CHECK_EQ(config_reply_topic("mesh-a/config/to/D/from/C", "C", "D"),
             std::string("mesh-a/config/to/C/from/D"));
    CHECK(config_reply_topic("mesh-a/command/to/D/from/C", "C", "D").empty());
    CHECK(config_reply_topic(request_topic, "", DEVICE_HEX).empty());
    CHECK(config_reply_topic(request_topic, ADMIN_HEX, "").empty());
}

void config_filters_cover_every_prefix_of_the_root()
{
    const auto filters = config_subscriptions("mesh-a/7F10/21A0", DEVICE_HEX);
    CHECK_EQ(filters.size(), std::size_t(3));
    CHECK_EQ(filters[0], std::string("mesh-a/config/to/0000000019AA0221/from/+"));
    CHECK_EQ(filters[1], std::string("mesh-a/7F10/config/to/0000000019AA0221/from/+"));
    CHECK_EQ(filters[2], std::string("mesh-a/7F10/21A0/config/to/0000000019AA0221/from/+"));
    CHECK(config_subscriptions("", "S").empty());
}

// A path in the working directory that is unique to this process.
std::string state_path(const char* name)
{
    return std::string("config_state_") + name + "_" + std::to_string(::getpid()) + ".json";
}

void the_state_survives_a_save_and_a_load()
{
    const std::string path = state_path("roundtrip");
    Device device(3);
    CHECK(applied(device.handle(request(4)), 4));
    CHECK(save_config_state(path, 4, device.state.config_json));
    CHECK(::access((path + ".tmp").c_str(), F_OK) != 0);
    ConfigState loaded;
    std::string error;
    CHECK(load_config_state(path, loaded, error));
    CHECK(error.empty());
    CHECK_EQ(loaded.applied_version, uint32_t(4));
    CHECK_EQ(loaded.config_json, device.state.config_json);
    CHECK(save_config_state(path, 5, device.state.config_json));
    CHECK(load_config_state(path, loaded, error));
    CHECK_EQ(loaded.applied_version, uint32_t(5));
    std::remove(path.c_str());
}

void a_missing_state_file_is_version_zero()
{
    ConfigState loaded;
    loaded.applied_version = 9;
    loaded.config_json = "{}";
    std::string error = "stale";
    CHECK(load_config_state(state_path("missing"), loaded, error));
    CHECK(error.empty());
    CHECK_EQ(loaded.applied_version, uint32_t(0));
    CHECK(loaded.config_json.empty());
}

void a_damaged_state_file_is_an_error_and_version_zero()
{
    const std::vector<std::string> damaged = {
        "",
        "not json",
        "{",
        "[]",
        "{\"appliedVersion\":3}",
        "{\"config\":{}}",
        "{\"appliedVersion\":-1,\"config\":{}}",
        "{\"appliedVersion\":4294967296,\"config\":{}}",
        "{\"appliedVersion\":\"3\",\"config\":{}}",
        "{\"appliedVersion\":3,\"config\":5}",
        "{\"appliedVersion\":3,\"config\":{}} trailing",
    };
    const std::string path = state_path("damaged");
    for (const std::string& text : damaged)
    {
        std::FILE* file = std::fopen(path.c_str(), "wb");
        CHECK(file != nullptr);
        if (file == nullptr)
        {
            return;
        }
        std::fwrite(text.data(), 1, text.size(), file);
        std::fclose(file);
        ConfigState loaded;
        loaded.applied_version = 9;
        std::string error;
        CHECK(!load_config_state(path, loaded, error));
        CHECK(!error.empty());
        CHECK_EQ(loaded.applied_version, uint32_t(0));
    }
    std::remove(path.c_str());
}

void saving_into_a_missing_directory_fails_without_a_leftover()
{
    CHECK(!save_config_state("no-such-directory/state.json", 4, "{}"));
    CHECK(::access("no-such-directory/state.json.tmp", F_OK) != 0);
}

void an_applied_request_is_what_the_state_file_holds()
{
    const std::string path = state_path("applied");
    ConfigState state;
    const ConfigOutcome outcome = handle_config(DEVICE,
                                                {ADMIN},
                                                state,
                                                request(7),
                                                [&path](uint32_t version, const std::string& config_json)
                                                { return save_config_state(path, version, config_json); });
    CHECK(applied(outcome, 7));
    ConfigState loaded;
    std::string error;
    CHECK(load_config_state(path, loaded, error));
    CHECK_EQ(loaded.applied_version, uint32_t(7));
    CHECK_EQ(loaded.config_json, state.config_json);
    // After a restart the same request is a repeat, an older one a conflict.
    Device restarted(loaded.applied_version);
    CHECK(applied(restarted.handle(request(7)), 7));
    CHECK(rejected(restarted.handle(request(6)), "VERSION_CONFLICT", 7));
    std::remove(path.c_str());
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"a_new_version_is_applied_and_saved", a_new_version_is_applied_and_saved},
        {"the_first_version_can_follow_an_empty_state", the_first_version_can_follow_an_empty_state},
        {"a_repeated_version_is_applied_again_and_changes_nothing",
         a_repeated_version_is_applied_again_and_changes_nothing},
        {"an_older_version_conflicts", an_older_version_conflicts},
        {"a_stranger_or_another_device_is_denied", a_stranger_or_another_device_is_denied},
        {"any_listed_admin_may_send", any_listed_admin_may_send},
        {"addresses_must_be_sixteen_upper_case_hex_digits", addresses_must_be_sixteen_upper_case_hex_digits},
        {"denied_is_decided_before_the_version_and_the_config",
         denied_is_decided_before_the_version_and_the_config},
        {"the_version_is_decided_before_the_config", the_version_is_decided_before_the_config},
        {"a_storage_failure_is_reported_and_changes_nothing",
         a_storage_failure_is_reported_and_changes_nothing},
        {"bad_values_and_keys_are_invalid_and_apply_nothing",
         bad_values_and_keys_are_invalid_and_apply_nothing},
        {"values_on_the_edge_of_their_range_are_applied", values_on_the_edge_of_their_range_are_applied},
        {"a_message_that_is_not_a_request_gets_no_reply", a_message_that_is_not_a_request_gets_no_reply},
        {"a_message_of_exactly_1024_bytes_is_read_and_one_more_byte_is_not",
         a_message_of_exactly_1024_bytes_is_read_and_one_more_byte_is_not},
        {"white_space_around_the_message_is_fine", white_space_around_the_message_is_fine},
        {"the_reply_echoes_the_id_it_was_given", the_reply_echoes_the_id_it_was_given},
        {"parse_serial_takes_only_upper_case_hex", parse_serial_takes_only_upper_case_hex},
        {"the_reply_goes_to_the_sender_with_the_device_in_from",
         the_reply_goes_to_the_sender_with_the_device_in_from},
        {"config_filters_cover_every_prefix_of_the_root", config_filters_cover_every_prefix_of_the_root},
        {"the_state_survives_a_save_and_a_load", the_state_survives_a_save_and_a_load},
        {"a_missing_state_file_is_version_zero", a_missing_state_file_is_version_zero},
        {"a_damaged_state_file_is_an_error_and_version_zero",
         a_damaged_state_file_is_an_error_and_version_zero},
        {"saving_into_a_missing_directory_fails_without_a_leftover",
         saving_into_a_missing_directory_fails_without_a_leftover},
        {"an_applied_request_is_what_the_state_file_holds", an_applied_request_is_what_the_state_file_holds},
    };
    return ut::run(cases);
}
