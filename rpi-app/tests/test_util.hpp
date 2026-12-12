// Helpers shared by the envelope, link and broker-config tests: hex and the protocol vector files.
#pragma once

#include <json-c/json.h>

#include <cstdint>
#include <string>
#include <vector>

#ifndef PROTOCOL_VECTORS_DIR
#error "PROTOCOL_VECTORS_DIR must point at protocol/vectors"
#endif

namespace testutil
{
inline int nibble(char c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10;
}

inline std::vector<uint8_t> from_hex(const std::string& hex)
{
    std::vector<uint8_t> bytes;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
    {
        bytes.push_back(static_cast<uint8_t>(nibble(hex[i]) * 16 + nibble(hex[i + 1])));
    }
    return bytes;
}

inline std::string to_hex(const std::vector<uint8_t>& bytes)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const uint8_t byte : bytes)
    {
        out += digits[byte >> 4];
        out += digits[byte & 0x0F];
    }
    return out;
}

// String member of a vector record; "" when absent.
inline std::string text(json_object* item, const char* key)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(item, key, &value) ? json_object_get_string(value) : "";
}

inline bool has(json_object* item, const char* key)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(item, key, &value);
}

inline int64_t number(json_object* item, const char* key)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(item, key, &value) ? json_object_get_int64(value) : -1;
}

// Parsed file under protocol/vectors, or nullptr; the caller json_object_put()s it.
inline json_object* load_vectors(const std::string& relative)
{
    return json_object_from_file((std::string(PROTOCOL_VECTORS_DIR) + "/" + relative).c_str());
}
} // namespace testutil
