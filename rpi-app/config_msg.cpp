#include "config_msg.hpp"

#include "broker_config.hpp"

#include <json-c/json.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>

namespace
{
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

constexpr std::size_t STATE_MAX_BYTES = 65536;
constexpr int64_t VERSION_MAX = 4294967295LL;

Json no_json() { return Json(nullptr, json_object_put); }

// ---- text ----

// A UTF-8 sequence is well formed when its lead byte, continuation bytes and second byte fit RFC 3629.
bool second_byte_ok(unsigned char lead, unsigned char second)
{
    return !((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F) ||
             (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F));
}

// Length of the sequence at `index`, 0 when it is stray, overlong, a surrogate, too large or cut short.
std::size_t utf8_length(const std::string& text, std::size_t index)
{
    const auto lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80)
    {
        return 1;
    }
    if (lead < 0xC2 || lead > 0xF4)
    {
        return 0;
    }
    const std::size_t length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
    for (std::size_t offset = 1; offset < length; ++offset)
    {
        const std::size_t at = index + offset;
        if (at >= text.size() || (static_cast<unsigned char>(text[at]) & 0xC0) != 0x80)
        {
            return 0;
        }
    }
    return second_byte_ok(lead, static_cast<unsigned char>(text[index + 1])) ? length : 0;
}

bool valid_utf8(const std::string& text)
{
    for (std::size_t index = 0; index < text.size();)
    {
        const std::size_t length = utf8_length(text, index);
        if (length == 0)
        {
            return false;
        }
        index += length;
    }
    return true;
}

void append_u_escape(std::string& out, unsigned unit)
{
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "\\u%04x", unit & 0xFFFFu);
    out += buffer;
}

// Valid UTF-8 text with every non-ASCII character written as \uXXXX (a surrogate pair above U+FFFF). json-c
// 0.18 on x86 rejects any byte >= 0x80 inside a string in strict mode (it compares a signed char), so the
// parser is only ever given ASCII; the decoded strings are the same bytes as in the message.
std::string ascii_escaped(const std::string& text)
{
    std::string out;
    for (std::size_t index = 0; index < text.size();)
    {
        const std::size_t length = utf8_length(text, index);
        const auto lead = static_cast<unsigned char>(text[index]);
        if (length == 1)
        {
            out += text[index];
        }
        else
        {
            unsigned code = lead & (0xFFu >> (length + 1));
            for (std::size_t offset = 1; offset < length; ++offset)
            {
                code = (code << 6) | (static_cast<unsigned char>(text[index + offset]) & 0x3Fu);
            }
            if (code >= 0x10000)
            {
                code -= 0x10000;
                append_u_escape(out, 0xD800 + (code >> 10));
                append_u_escape(out, 0xDC00 + (code & 0x3FF));
            }
            else
            {
                append_u_escape(out, code);
            }
        }
        index += length;
    }
    return out;
}

std::string hex16(uint64_t value)
{
    char buffer[17];
    std::snprintf(buffer, sizeof buffer, "%016llX", static_cast<unsigned long long>(value));
    return buffer;
}

// ---- JSON access (json-c); every helper tolerates a null or wrongly typed object ----

bool is_type(json_object* object, json_type type)
{
    return object != nullptr && json_object_is_type(object, type);
}

json_object* member(json_object* object, const char* key)
{
    json_object* value = nullptr;
    if (!is_type(object, json_type_object) || !json_object_object_get_ex(object, key, &value))
    {
        return nullptr;
    }
    return value;
}

// Strict: a JSON boolean or string is not an integer, and neither is 4.0.
bool int_value(json_object* object, int64_t& value)
{
    if (!is_type(object, json_type_int))
    {
        return false;
    }
    value = json_object_get_int64(object);
    return true;
}

std::optional<std::string> string_of(json_object* object)
{
    if (!is_type(object, json_type_string))
    {
        return std::nullopt;
    }
    const auto length = static_cast<std::size_t>(json_object_get_string_len(object));
    return std::string(json_object_get_string(object), length);
}

// No white space; "/" is left as it is where this json-c can (older ones always write "\/").
std::string compact(json_object* object)
{
#ifdef JSON_C_TO_STRING_NOSLASHESCAPE
    return json_object_to_json_string_ext(object, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
#else
    return json_object_to_json_string_ext(object, JSON_C_TO_STRING_PLAIN);
#endif
}

// One JSON value and nothing but white space after it; a null Json otherwise.
Json parse_json(const std::string& text)
{
    json_tokener* tokener = json_tokener_new();
    if (tokener == nullptr)
    {
        return no_json();
    }
    json_tokener_set_flags(tokener, JSON_TOKENER_STRICT);
    Json result(json_tokener_parse_ex(tokener, text.data(), static_cast<int>(text.size())), json_object_put);
    const bool complete = tokener->err == json_tokener_success;
    const auto used = static_cast<std::size_t>(tokener->char_offset);
    json_tokener_free(tokener);
    if (!complete || text.find_first_not_of(" \t\r\n", used) != std::string::npos)
    {
        return no_json();
    }
    return result;
}

// Exactly these keys, no more and no fewer.
bool exact_keys(json_object* object, std::initializer_list<const char*> keys)
{
    if (!is_type(object, json_type_object) ||
        static_cast<std::size_t>(json_object_object_length(object)) != keys.size())
    {
        return false;
    }
    for (const char* key : keys)
    {
        if (member(object, key) == nullptr)
        {
            return false;
        }
    }
    return true;
}

bool flag(json_object* section, const char* key) { return is_type(member(section, key), json_type_boolean); }

bool whole(json_object* section, const char* key) { return is_type(member(section, key), json_type_int); }

bool ranged(json_object* section, const char* key, int64_t low, int64_t high)
{
    int64_t value = 0;
    return int_value(member(section, key), value) && value >= low && value <= high;
}

bool text_within(json_object* section, const char* key, std::size_t limit)
{
    const auto text = string_of(member(section, key));
    return text && text->size() <= limit;
}

// ---- rule 6: the keys and ranges of the `config` object ----

bool sensors_valid(json_object* sensors)
{
    return exact_keys(sensors, {"temp", "pulse", "press", "gnss", "imu", "period"}) &&
           flag(sensors, "temp") && flag(sensors, "pulse") && flag(sensors, "press") &&
           flag(sensors, "gnss") && flag(sensors, "imu") && ranged(sensors, "period", 5, 300);
}

bool bandwidth_valid(json_object* lora)
{
    int64_t bandwidth = 0;
    return int_value(member(lora, "bw"), bandwidth) &&
           (bandwidth == 125 || bandwidth == 250 || bandwidth == 500);
}

bool lora_valid(json_object* lora)
{
    return exact_keys(lora, {"enable", "freq", "sf", "bw", "txPwr"}) && flag(lora, "enable") &&
           whole(lora, "freq") && whole(lora, "txPwr") && ranged(lora, "sf", 7, 12) && bandwidth_valid(lora);
}

bool wifi_lte_valid(json_object* wifi, json_object* lte)
{
    return exact_keys(wifi, {"enable", "ssid"}) && flag(wifi, "enable") && text_within(wifi, "ssid", 32) &&
           exact_keys(lte, {"enable", "apn"}) && flag(lte, "enable") && text_within(lte, "apn", 64);
}

bool mqtt_valid(json_object* mqtt)
{
    return exact_keys(mqtt, {"broker", "root", "path"}) && text_within(mqtt, "broker", 128) &&
           text_within(mqtt, "root", 128) && text_within(mqtt, "path", 128);
}

// deviceSerial is compared as decimal text, which also holds for numbers above INT64_MAX.
bool serial_matches(json_object* value, uint64_t serial)
{
    return is_type(value, json_type_int) && compact(value) == std::to_string(serial);
}

const std::initializer_list<const char*> TOP_KEYS = {
    "deviceSerial", "userId", "defaultDst", "sensors", "lora", "wifi", "lte", "mqtt"};

bool config_valid(json_object* config, uint64_t serial)
{
    return exact_keys(config, TOP_KEYS) && serial_matches(member(config, "deviceSerial"), serial) &&
           whole(config, "userId") && whole(config, "defaultDst") &&
           sensors_valid(member(config, "sensors")) && lora_valid(member(config, "lora")) &&
           wifi_lte_valid(member(config, "wifi"), member(config, "lte")) &&
           mqtt_valid(member(config, "mqtt"));
}

// ---- rules 1 and 2 ----

// Rule 1. On false `why` says what was wrong; on true `root` holds the request and `version` its version.
bool parse_request(const std::string& raw, Json& root, uint32_t& version, std::string& why)
{
    if (raw.size() > CONFIG_MAX_BYTES)
    {
        why = "message over 1024 bytes";
        return false;
    }
    root = valid_utf8(raw) ? parse_json(ascii_escaped(raw)) : no_json();
    if (!is_type(root.get(), json_type_object))
    {
        why = "not a JSON object in UTF-8";
        return false;
    }
    for (const char* key : {"id", "from", "to", "op", "version", "config"})
    {
        if (member(root.get(), key) == nullptr)
        {
            why = std::string("no key ") + key;
            return false;
        }
    }
    int64_t number = 0;
    if (!int_value(member(root.get(), "version"), number) || number < 1 || number > VERSION_MAX)
    {
        why = "version is not an integer in 1..4294967295";
        return false;
    }
    version = static_cast<uint32_t>(number);
    return true;
}

// Rule 2 passes: `to` is this device and `from` one of its administrators.
bool addressed_and_allowed(json_object* request, uint64_t device_serial, const std::vector<uint64_t>& admins)
{
    const auto to = string_of(member(request, "to"));
    const auto from = string_of(member(request, "from"));
    uint64_t sender = 0;
    return to && *to == hex16(device_serial) && from && config_parse_serial(*from, sender) &&
           std::find(admins.begin(), admins.end(), sender) != admins.end();
}

std::string client_of(json_object* request)
{
    const auto from = string_of(member(request, "from"));
    uint64_t number = 0;
    return from && config_parse_serial(*from, number) ? *from : std::string();
}

// The answer to `request`: APPLIED when `error` is null, else ERROR with that class. `version` is the
// version the device has applied after handling the request.
ConfigOutcome answer(json_object* request, uint32_t version, const char* error, bool changed)
{
    json_object* reply = json_object_new_object();
    json_object_object_add(reply, "id", json_object_get(member(request, "id")));
    json_object_object_add(reply, "status", json_object_new_string(error == nullptr ? "APPLIED" : "ERROR"));
    json_object_object_add(reply, "version", json_object_new_int64(version));
    if (error != nullptr)
    {
        json_object_object_add(reply, "error", json_object_new_string(error));
    }
    ConfigOutcome outcome;
    outcome.reply = compact(reply);
    json_object_put(reply);
    outcome.changed = changed;
    outcome.client = client_of(request);
    outcome.log =
        error == nullptr ? "applied version " + std::to_string(version) : std::string("rejected: ") + error;
    return outcome;
}

bool decode_state(const std::string& text, ConfigState& state)
{
    const Json root = text.size() > STATE_MAX_BYTES ? no_json() : parse_json(text);
    json_object* config = member(root.get(), "config");
    int64_t version = 0;
    if (!int_value(member(root.get(), "appliedVersion"), version) || version < 0 || version > VERSION_MAX ||
        !is_type(config, json_type_object))
    {
        return false;
    }
    state.applied_version = static_cast<uint32_t>(version);
    state.config_json = compact(config);
    return true;
}
} // namespace

bool config_parse_serial(const std::string& hex, uint64_t& serial)
{
    if (hex.size() != 16)
    {
        return false;
    }
    uint64_t value = 0;
    for (const char c : hex)
    {
        const bool digit = c >= '0' && c <= '9';
        if (!digit && (c < 'A' || c > 'F'))
        {
            return false;
        }
        value = value * 16 + static_cast<uint64_t>(digit ? c - '0' : c - 'A' + 10);
    }
    serial = value;
    return true;
}

ConfigOutcome handle_config(uint64_t device_serial,
                            const std::vector<uint64_t>& admins,
                            ConfigState& state,
                            const std::string& raw,
                            const ConfigSave& save)
{
    Json root = no_json();
    uint32_t version = 0;
    std::string why;
    if (!parse_request(raw, root, version, why))
    {
        ConfigOutcome ignored;
        ignored.log = "ignored: " + why;
        return ignored;
    }
    json_object* request = root.get();
    if (!addressed_and_allowed(request, device_serial, admins))
    {
        return answer(request, state.applied_version, "DENIED", false);
    }
    if (version < state.applied_version)
    {
        return answer(request, state.applied_version, "VERSION_CONFLICT", false);
    }
    if (version == state.applied_version)
    {
        return answer(request, state.applied_version, nullptr, false);
    }
    json_object* config = member(request, "config");
    if (!config_valid(config, device_serial))
    {
        return answer(request, state.applied_version, "INVALID", false);
    }
    const std::string config_json = compact(config);
    if (!save(version, config_json))
    {
        return answer(request, state.applied_version, "STORAGE_ERROR", false);
    }
    state.applied_version = version;
    state.config_json = config_json;
    return answer(request, version, nullptr, true);
}

std::string config_reply_topic(const std::string& request_topic,
                               const std::string& from_hex,
                               const std::string& device_hex)
{
    const auto marker = request_topic.find("/config/to/");
    if (marker == std::string::npos || from_hex.empty() || device_hex.empty())
    {
        return {};
    }
    return request_topic.substr(0, marker) + "/config/to/" + from_hex + "/from/" + device_hex;
}

std::vector<std::string> config_subscriptions(const std::string& topic_root, const std::string& serial)
{
    return message_subscriptions(topic_root, "config", serial);
}

bool load_config_state(const std::string& path, ConfigState& state, std::string& error)
{
    state = ConfigState {};
    error.clear();
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
    {
        if (errno == ENOENT)
        {
            return true;
        }
        error = "cannot read " + path + ": " + std::strerror(errno);
        return false;
    }
    std::string text;
    char buffer[512];
    std::size_t count = 0;
    while (text.size() <= STATE_MAX_BYTES && (count = std::fread(buffer, 1, sizeof buffer, file)) > 0)
    {
        text.append(buffer, count);
    }
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    if (failed)
    {
        error = "cannot read " + path;
        return false;
    }
    if (!decode_state(text, state))
    {
        state = ConfigState {};
        error = path + ": not a config state file";
        return false;
    }
    return true;
}

bool save_config_state(const std::string& path, uint32_t version, const std::string& config_json)
{
    const std::string temporary = path + ".tmp";
    const std::string text = "{\"appliedVersion\":" + std::to_string(version) +
                             ",\"config\":" + (config_json.empty() ? "{}" : config_json) + "}\n";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (file == nullptr)
    {
        return false;
    }
    bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size() && std::fflush(file) == 0 &&
              fsync(fileno(file)) == 0;
    ok = std::fclose(file) == 0 && ok;
    ok = ok && std::rename(temporary.c_str(), path.c_str()) == 0;
    if (!ok)
    {
        std::remove(temporary.c_str());
    }
    return ok;
}
