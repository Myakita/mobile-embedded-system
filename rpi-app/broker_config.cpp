#include "broker_config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace
{
std::string trim(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
    {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
    {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool parse_port(const std::string& value, uint16_t& port)
{
    if (value.empty() || value.size() > 5)
    {
        return false;
    }
    unsigned number = 0;
    for (const char c : value)
    {
        if (!std::isdigit(static_cast<unsigned char>(c)))
        {
            return false;
        }
        number = number * 10 + static_cast<unsigned>(c - '0');
    }
    if (number == 0 || number > 65535)
    {
        return false;
    }
    port = static_cast<uint16_t>(number);
    return true;
}

bool is_hex(const std::string& text)
{
    for (const char c : text)
    {
        if (!std::isxdigit(static_cast<unsigned char>(c)))
        {
            return false;
        }
    }
    return !text.empty();
}

std::vector<uint8_t> hex_bytes(const std::string& text)
{
    std::vector<uint8_t> bytes;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2)
    {
        bytes.push_back(static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
    }
    return bytes;
}

bool parse_serial(const std::string& value, std::string& serial)
{
    if (value.size() != 16 || !is_hex(value))
    {
        return false;
    }
    serial = value;
    for (char& c : serial)
    {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return true;
}

bool parse_key_id(const std::string& text, uint64_t& id)
{
    uint64_t value = 0;
    if (text.empty() || text.size() > 20)
    {
        return false;
    }
    for (const char c : text)
    {
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (!std::isdigit(static_cast<unsigned char>(c)) || value > (UINT64_MAX - digit) / 10)
        {
            return false;
        }
        value = value * 10 + digit;
    }
    id = value;
    return true;
}

// "<keyId>:<profile>:<hex>"; the message never contains the key.
bool parse_key(const std::string& value, std::vector<EnvelopeKey>& keys, std::string& error)
{
    error.clear();
    const auto first = value.find(':');
    const auto second = first == std::string::npos ? first : value.find(':', first + 1);
    if (second == std::string::npos || value.find(':', second + 1) != std::string::npos)
    {
        error = "key: expected <keyId>:<profile>:<hex>";
        return false;
    }
    EnvelopeKey key;
    const std::string profile = value.substr(first + 1, second - first - 1);
    const std::string hex = value.substr(second + 1);
    if (!parse_key_id(value.substr(0, first), key.id))
    {
        error = "key: keyId must be a decimal number below 2^64";
    }
    else if (!envelope_parse_profile(profile, key.profile))
    {
        error = "key: unknown profile '" + profile + "'";
    }
    else if (!is_hex(hex) || hex.size() != 2 * envelope_key_size(key.profile))
    {
        error = "key: " + profile + " needs " + std::to_string(2 * envelope_key_size(key.profile)) +
                " hex digits";
    }
    else if (keys.size() >= MAX_ENVELOPE_KEYS)
    {
        error = "key: at most " + std::to_string(MAX_ENVELOPE_KEYS) + " keys";
    }
    else if (std::any_of(
                 keys.begin(), keys.end(), [&key](const EnvelopeKey& known) { return known.id == key.id; }))
    {
        error = "key: duplicate keyId " + std::to_string(key.id);
    }
    if (!error.empty())
    {
        return false;
    }
    key.key = hex_bytes(hex);
    keys.push_back(std::move(key));
    return true;
}

// "admin=<16 hex>": the message never has to say more than which rule failed.
bool parse_admin(const std::string& value, std::vector<std::string>& admins, std::string& error)
{
    std::string admin;
    error.clear();
    if (!parse_serial(value, admin))
    {
        error = "admin: expected 16 hex digits";
    }
    else if (admins.size() >= MAX_ADMINS)
    {
        error = "admin: at most " + std::to_string(MAX_ADMINS) + " admins";
    }
    else if (std::find(admins.begin(), admins.end(), admin) != admins.end())
    {
        error = "admin: duplicate " + admin;
    }
    else
    {
        admins.push_back(admin);
    }
    return error.empty();
}

bool is_path_name(const std::string& name)
{
    return !name.empty() && name.size() <= 16 &&
           std::all_of(name.begin(),
                       name.end(),
                       [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); });
}

// "path=<name>:<host>:<port>": the host has no ':', so exactly two ':' separate the three parts.
bool parse_path(const std::string& value, std::vector<BrokerPath>& paths, std::string& error)
{
    error.clear();
    const auto first = value.find(':');
    const auto second = first == std::string::npos ? first : value.find(':', first + 1);
    if (second == std::string::npos || value.find(':', second + 1) != std::string::npos)
    {
        error = "path: expected <name>:<host>:<port>";
        return false;
    }
    BrokerPath path;
    path.name = value.substr(0, first);
    path.host = value.substr(first + 1, second - first - 1);
    if (!is_path_name(path.name))
    {
        error = "path: name must be 1-16 characters of a-z, 0-9";
    }
    else if (path.host.empty())
    {
        error = "path: host must not be empty";
    }
    else if (!parse_port(value.substr(second + 1), path.port))
    {
        error = "path: port expected 1-65535";
    }
    else if (paths.size() >= MAX_PATHS)
    {
        error = "path: at most " + std::to_string(MAX_PATHS) + " paths";
    }
    else if (std::any_of(paths.begin(),
                         paths.end(),
                         [&path](const BrokerPath& known) { return known.name == path.name; }))
    {
        error = "path: duplicate name";
    }
    if (error.empty())
    {
        paths.push_back(std::move(path));
    }
    return error.empty();
}

// "direct=<address>:<port>": the address is everything before the last ':'. DirectServer::open takes IPv4
// only.
bool parse_direct(const std::string& value, BrokerConfig& config, std::string& error)
{
    error.clear();
    const auto colon = value.rfind(':');
    if (!config.direct_host.empty())
    {
        error = "direct: at most one direct= line";
    }
    else if (colon == std::string::npos || colon == 0)
    {
        error = "direct: expected <address>:<port>, address not empty";
    }
    else if (!parse_port(value.substr(colon + 1), config.direct_port))
    {
        error = "direct: port expected 1-65535";
    }
    else
    {
        config.direct_host = value.substr(0, colon);
    }
    return error.empty();
}

enum class Special
{
    No,
    Ok,
    Bad
};

// The device's own identity and what it may be told: serial, admin, state.
Special
assign_device(BrokerConfig& config, const std::string& key, const std::string& value, std::string& error)
{
    bool ok = true;
    if (key == "serial")
    {
        ok = parse_serial(value, config.serial);
        error = ok ? "" : "serial: expected 16 hex digits";
    }
    else if (key == "admin")
    {
        ok = parse_admin(value, config.admins, error);
    }
    else if (key == "state")
    {
        ok = !value.empty();
        error = ok ? "" : "state: expected a file path";
        if (ok)
        {
            config.state_path = value;
        }
    }
    else
    {
        return Special::No;
    }
    return ok ? Special::Ok : Special::Bad;
}

// The keys with their own syntax. Special::No: `key` is a plain string setting, handled by assign().
Special
assign_special(BrokerConfig& config, const std::string& key, const std::string& value, std::string& error)
{
    bool ok = true;
    if (key == "port")
    {
        ok = parse_port(value, config.port);
        error = ok ? "" : "port: expected 1-65535, got '" + value + "'";
    }
    else if (key == "publish_topic")
    {
        ok = !value.empty() && value.find_first_of("+#") == std::string::npos;
        error = ok ? "" : "publish_topic must name an exact MQTT topic";
        if (ok)
        {
            config.publish_topics.insert(value);
        }
    }
    else if (key == "key")
    {
        ok = parse_key(value, config.keys, error);
    }
    else if (key == "path")
    {
        ok = parse_path(value, config.paths, error);
    }
    else if (key == "direct")
    {
        ok = parse_direct(value, config, error);
    }
    else
    {
        return assign_device(config, key, value, error);
    }
    return ok ? Special::Ok : Special::Bad;
}

bool assign(BrokerConfig& config, const std::string& key, const std::string& value, std::string& error)
{
    const Special special = assign_special(config, key, value, error);
    if (special != Special::No)
    {
        return special == Special::Ok;
    }
    std::string* target = nullptr;
    if (key == "host")
    {
        target = &config.host;
    }
    else if (key == "user")
    {
        target = &config.user;
    }
    else if (key == "password")
    {
        target = &config.password;
    }
    else if (key == "cafile")
    {
        target = &config.cafile;
    }
    else if (key == "topic_root")
    {
        target = &config.topic_root;
    }
    else if (key == "client_id")
    {
        target = &config.client_id;
    }
    if (target == nullptr)
    {
        error = "unknown key '" + key + "'";
        return false;
    }
    *target = value;
    return true;
}

bool check_required(const BrokerConfig& config, std::string& error)
{
    if (config.host.empty())
    {
        error = "host is required";
    }
    else if (config.cafile.empty())
    {
        error = "cafile is required";
    }
    else if (config.topic_root.empty())
    {
        error = "topic_root is required";
    }
    else if (!config.direct_host.empty() && (config.serial.empty() || config.keys.empty()))
    {
        error = "direct needs serial= and at least one key=";
    }
    return error.empty();
}
} // namespace

bool parse_broker_config(std::istream& in, BrokerConfig& config, std::string& error)
{
    error.clear();
    config.publish_topics.clear();
    config.keys.clear();
    config.admins.clear();
    config.state_path.clear();
    config.paths.clear();
    config.direct_host.clear();
    config.direct_port = 0;
    std::string line;
    for (int number = 1; std::getline(in, line); ++number)
    {
        const std::string text = trim(line);
        if (text.empty() || text[0] == '#')
        {
            continue;
        }
        const auto eq = text.find('=');
        if (eq == std::string::npos)
        {
            error = "line " + std::to_string(number) + ": expected key=value";
            return false;
        }
        std::string problem;
        if (!assign(config, trim(text.substr(0, eq)), trim(text.substr(eq + 1)), problem))
        {
            error = "line " + std::to_string(number) + ": " + problem;
            return false;
        }
    }
    return check_required(config, error);
}

bool load_broker_config(const std::string& path, BrokerConfig& config, std::string& error)
{
    std::ifstream in(path);
    if (!in)
    {
        error = "cannot open " + path;
        return false;
    }
    if (!parse_broker_config(in, config, error))
    {
        error = path + ": " + error;
        return false;
    }
    return true;
}

std::vector<std::string> command_subscriptions(const std::string& topic_root, const std::string& serial)
{
    return message_subscriptions(topic_root, "command", serial);
}

std::vector<std::string>
message_subscriptions(const std::string& topic_root, const std::string& kind, const std::string& serial)
{
    std::vector<std::string> filters;
    std::string prefix;
    std::size_t begin = 0;
    while (begin <= topic_root.size())
    {
        const auto slash = topic_root.find('/', begin);
        const std::size_t end = slash == std::string::npos ? topic_root.size() : slash;
        if (end > begin)
        {
            prefix += (prefix.empty() ? "" : "/") + topic_root.substr(begin, end - begin);
            filters.push_back(prefix + "/" + kind + "/to/" + serial + "/from/+");
        }
        begin = end + 1;
    }
    return filters;
}
