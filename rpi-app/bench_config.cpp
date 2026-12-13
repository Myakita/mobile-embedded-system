#include "bench_config.hpp"

#include "config_msg.hpp"

#include <json-c/json.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

// What a vector's `state` describes: the device and the storage it runs on.
struct Device
{
    uint64_t serial {0};
    std::vector<uint64_t> admins;
    ConfigState state;
    bool storage_fails {false};
};

// json-c reads a JSON null as a null pointer, so a missing key and a null value look the same here.
json_object* get(json_object* object, const char* key)
{
    json_object* value = nullptr;
    return object != nullptr && json_object_object_get_ex(object, key, &value) ? value : nullptr;
}

bool is(json_object* value, json_type type) { return value != nullptr && json_object_is_type(value, type); }

bool read_device(json_object* state, Device& device)
{
    json_object* serial = get(state, "deviceSerial");
    json_object* admins = get(state, "admins");
    json_object* applied = get(state, "appliedVersion");
    if (!is(serial, json_type_int) || !is(admins, json_type_array) || !is(applied, json_type_int))
    {
        return false;
    }
    device.serial = static_cast<uint64_t>(json_object_get_int64(serial));
    for (std::size_t index = 0; index < json_object_array_length(admins); ++index)
    {
        json_object* admin = json_object_array_get_idx(admins, index);
        device.admins.push_back(static_cast<uint64_t>(json_object_get_int64(admin)));
    }
    device.state.applied_version = static_cast<uint32_t>(json_object_get_int64(applied));
    device.storage_fails = json_object_get_boolean(get(state, "storageFails")) != 0;
    return true;
}

// The raw message of a vector: requestText as it is, else the request object as compact JSON.
bool read_message(json_object* item, std::string& raw)
{
    json_object* text = get(item, "requestText");
    json_object* request = get(item, "request");
    if (is(text, json_type_string))
    {
        raw.assign(json_object_get_string(text), static_cast<std::size_t>(json_object_get_string_len(text)));
        return true;
    }
    if (is(request, json_type_object))
    {
        raw = json_object_to_json_string_ext(request, JSON_C_TO_STRING_PLAIN);
        return true;
    }
    return false;
}

// Empty when the outcome is what the vector says (reply compared as JSON, not as text), else what differs.
std::string mismatch(json_object* item, const ConfigOutcome& outcome, const ConfigState& state)
{
    json_object* after = get(item, "appliedVersionAfter");
    json_object* expected = get(item, "reply");
    if (!is(after, json_type_int) || json_object_get_int64(after) != state.applied_version)
    {
        return "appliedVersionAfter is " + std::to_string(state.applied_version);
    }
    if (expected == nullptr)
    {
        return outcome.reply ? "expected no reply, got " + *outcome.reply : std::string();
    }
    if (!outcome.reply)
    {
        return "expected a reply, got none";
    }
    const Json actual(json_tokener_parse(outcome.reply->c_str()), json_object_put);
    return actual && json_object_equal(expected, actual.get()) ? std::string() : "reply is " + *outcome.reply;
}

bool run_vector(json_object* item)
{
    json_object* name = get(item, "name");
    const std::string label = is(name, json_type_string) ? json_object_get_string(name) : "?";
    Device device;
    std::string raw;
    if (!read_device(get(item, "state"), device) || !read_message(item, raw))
    {
        std::printf("FAIL %s: the vector is malformed\n", label.c_str());
        return false;
    }
    const bool storage_fails = device.storage_fails;
    const ConfigOutcome outcome =
        handle_config(device.serial,
                      device.admins,
                      device.state,
                      raw,
                      [storage_fails](uint32_t, const std::string&) { return !storage_fails; });
    const std::string problem = mismatch(item, outcome, device.state);
    if (!problem.empty())
    {
        std::printf("FAIL %s: %s\n", label.c_str(), problem.c_str());
        return false;
    }
    std::printf("PASS %s: %s\n", label.c_str(), outcome.log.c_str());
    return true;
}
} // namespace

int run_bench_config(const char* fixture_path)
{
    const Json vectors(json_object_from_file(fixture_path), json_object_put);
    if (!vectors || !json_object_is_type(vectors.get(), json_type_array) ||
        json_object_array_length(vectors.get()) == 0)
    {
        std::fprintf(stderr, "edge bench: invalid config vector fixture\n");
        return 1;
    }
    int failed = 0;
    for (std::size_t index = 0; index < json_object_array_length(vectors.get()); ++index)
    {
        failed += run_vector(json_object_array_get_idx(vectors.get(), index)) ? 0 : 1;
    }
    std::fflush(stdout);
    return failed == 0 ? 0 : 1;
}
