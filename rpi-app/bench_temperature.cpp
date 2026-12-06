#include "bench_temperature.hpp"

#include "broker_config.hpp"
#include "mqtt.hpp"

#include <json-c/json.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

namespace
{
using namespace std::chrono_literals;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

struct State
{
    int64_t version {0};
    int seconds {5};
    bool returned {false};
};

struct Descriptor
{
    int value;
    explicit Descriptor(int fd)
        : value(fd)
    {
    }
    ~Descriptor()
    {
        if (value >= 0)
        {
            close(value);
        }
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
};

int lock_state(const std::filesystem::path& path)
{
    auto lock_path = path;
    lock_path += ".lock";
    const int fd = open(lock_path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

bool valid_period(int64_t value) { return value >= 5 && value <= 300; }

bool load_state(const std::filesystem::path& path, State& state)
{
    std::error_code error;
    const bool exists = std::filesystem::exists(path, error);
    if (error || !exists)
    {
        return !error;
    }
    std::ifstream in(path);
    return (in >> state.version >> state.seconds >> state.returned) && (in >> std::ws).eof() &&
           state.version >= 0 && valid_period(state.seconds);
}

bool save_state(const std::filesystem::path& path, const State& state)
{
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream out(temporary, std::ios::trunc);
    out << state.version << ' ' << state.seconds << ' ' << state.returned << '\n';
    out.close();
    if (!out)
    {
        return false;
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    return !error;
}

json_object* field(json_object* object, const char* key, json_type type)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(object, key, &value) && json_object_is_type(value, type) ? value
                                                                                              : nullptr;
}

std::string_view string_field(json_object* object, const char* key)
{
    auto* value = field(object, key, json_type_string);
    if (value == nullptr)
    {
        return {};
    }
    return {json_object_get_string(value), static_cast<std::size_t>(json_object_get_string_len(value))};
}

bool valid_id(std::string_view id)
{
    if (id.size() != 36)
    {
        return false;
    }
    for (std::size_t i = 0; i < id.size(); ++i)
    {
        const bool separator = i == 8 || i == 13 || i == 18 || i == 23;
        const bool hex = (id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f') ||
                         (id[i] >= 'A' && id[i] <= 'F');
        if ((separator && id[i] != '-') || (!separator && !hex))
        {
            return false;
        }
    }
    return true;
}

const char* apply_period(json_object* request, State& next)
{
    auto* version = field(request, "version", json_type_int);
    auto* seconds = field(request, "seconds", json_type_int);
    if (version == nullptr || seconds == nullptr || !valid_period(json_object_get_int64(seconds)))
    {
        return "invalid";
    }
    const auto requested_version = json_object_get_int64(version);
    const auto period = json_object_get_int(seconds);
    if (requested_version == next.version && period == next.seconds)
    {
        return "applied";
    }
    if (next.version == std::numeric_limits<int64_t>::max() || requested_version != next.version + 1)
    {
        return "version conflict";
    }
    next.version = requested_version;
    next.seconds = period;
    return "applied";
}

const char* apply(json_object* request, State& next)
{
    if (string_field(request, "from") != "bench-app" || string_field(request, "to") != "temperature")
    {
        return "denied";
    }
    const auto operation = string_field(request, "op");
    const auto fields = json_object_object_length(request);
    if (operation == "period" && fields == 6)
    {
        return apply_period(request, next);
    }
    if (operation == "RETURN" && fields == 4)
    {
        if (next.returned)
        {
            return "already returned";
        }
        next.returned = true;
        return "applied";
    }
    return operation == "status" && fields == 4 ? "applied" : "unsupported";
}

Json parse_request(const std::string& payload)
{
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(), json_tokener_free);
    json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    Json request(json_tokener_parse_ex(parser.get(), payload.data(), static_cast<int>(payload.size())),
                 json_object_put);
    if (json_tokener_get_error(parser.get()) != json_tokener_success ||
        !json_object_is_type(request.get(), json_type_object))
    {
        request.reset();
    }
    return request;
}

void publish_json(Mqtt& mqtt, const char* topic, json_object* value, int qos)
{
    const std::string_view payload(json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN));
    mqtt.publish(topic, reinterpret_cast<const uint8_t*>(payload.data()), payload.size(), qos, 1s);
}

std::string
reply_to(const std::string& payload, const std::filesystem::path& path, State& state, bool direct = false)
{
    Json request = parse_request(payload);
    if (!request)
    {
        return {};
    }
    const auto id = string_field(request.get(), "id");
    if (!valid_id(id))
    {
        return {};
    }
    State next = state;
    const bool direct_sample = direct && json_object_object_length(request.get()) == 4 &&
                               string_field(request.get(), "from") == "bench-app" &&
                               string_field(request.get(), "to") == "temperature" &&
                               string_field(request.get(), "op") == "sample";
    const char* status = direct_sample ? "applied" : apply(request.get(), next);
    if (next.version != state.version || next.returned != state.returned)
    {
        if (save_state(path, next))
        {
            state = next;
        }
        else
        {
            status = "storage error";
        }
    }
    Json reply(json_object_new_object(), json_object_put);
    json_object_object_add(reply.get(), "id", json_object_new_string_len(id.data(), id.size()));
    json_object_object_add(reply.get(), "status", json_object_new_string(status));
    json_object_object_add(reply.get(), "version", json_object_new_int64(state.version));
    json_object_object_add(reply.get(), "seconds", json_object_new_int(state.seconds));
    json_object_object_add(reply.get(), "returned", json_object_new_boolean(state.returned));
    if (direct_sample)
    {
        json_object_object_add(reply.get(), "celsius", json_object_new_double(21.5));
    }
    return json_object_to_json_string_ext(reply.get(), JSON_C_TO_STRING_PLAIN);
}

bool receive_exact(int fd, void* data, std::size_t length)
{
    auto* bytes = static_cast<unsigned char*>(data);
    while (length != 0)
    {
        const auto count = recv(fd, bytes, length, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        bytes += count;
        length -= static_cast<std::size_t>(count);
    }
    return true;
}

bool send_exact(int fd, std::string_view payload)
{
    while (!payload.empty())
    {
        const auto count = send(fd, payload.data(), payload.size(), MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        payload.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}

bool serve_direct_frame(int fd, const std::filesystem::path& path, State& state)
{
    uint16_t length = 0;
    if (!receive_exact(fd, &length, sizeof(length)))
    {
        return false;
    }
    length = ntohs(length);
    if (length == 0 || length > 1024)
    {
        return false;
    }
    std::string request(length, '\0');
    if (!receive_exact(fd, request.data(), request.size()))
    {
        return false;
    }
    const std::string reply = reply_to(request, path, state, true);
    if (reply.empty())
    {
        return false;
    }
    const uint16_t header = htons(static_cast<uint16_t>(reply.size()));
    return send_exact(fd, {reinterpret_cast<const char*>(&header), sizeof(header)}) && send_exact(fd, reply);
}

int serve_direct_clients(int server, const std::filesystem::path& path, State& state)
{
    for (;;)
    {
        const Descriptor client(accept4(server, nullptr, nullptr, SOCK_CLOEXEC));
        if (client.value < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            std::perror("edge bench direct accept");
            return 1;
        }
        const timeval timeout {3, 0};
        if (setsockopt(client.value, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            setsockopt(client.value, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0)
        {
            continue;
        }
        while (serve_direct_frame(client.value, path, state))
        {
        }
    }
}
} // namespace

int run_bench_temperature(const char* broker_path, const char* state_path)
{
    BrokerConfig config;
    State state;
    std::string error;
    const Descriptor lock(lock_state(state_path));
    if (lock.value < 0 || !load_broker_config(broker_path, config, error) || !load_state(state_path, state))
    {
        std::fprintf(
            stderr, "edge bench: cannot load broker settings or instrument state: %s\n", error.c_str());
        return 1;
    }

    config.client_id += "-bench-temperature";
    Mqtt mqtt;
    if (!mqtt.open(config, 10s, "bench/temperature/request"))
    {
        std::fprintf(stderr, "edge bench: %s\n", mqtt.last_error().c_str());
        return 1;
    }
    auto last_sample = std::chrono::steady_clock::now();
    for (;;)
    {
        auto request = mqtt.receive(100ms);
        if (request)
        {
            const auto response = reply_to(*request, state_path, state);
            if (!response.empty())
            {
                mqtt.publish("bench/temperature/reply",
                             reinterpret_cast<const uint8_t*>(response.data()),
                             response.size(),
                             1,
                             1s);
            }
        }
        if (std::chrono::steady_clock::now() - last_sample >= std::chrono::seconds(state.seconds))
        {
            Json sample(json_object_new_object(), json_object_put);
            json_object_object_add(sample.get(), "celsius", json_object_new_double(21.5));
            publish_json(mqtt, "bench/temperature/sample", sample.get(), 0);
            last_sample = std::chrono::steady_clock::now();
        }
    }
}

int run_bench_direct(const char* port, const char* state_path)
{
    unsigned value = 0;
    const std::string_view input(port);
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
    State state;
    const Descriptor lock(lock_state(state_path));
    if (parsed.ec != std::errc {} || parsed.ptr != input.data() + input.size() || value == 0 ||
        value > 65535 || lock.value < 0 || !load_state(state_path, state))
    {
        std::fprintf(stderr, "edge bench: invalid direct port or unavailable instrument state\n");
        return 1;
    }
    const Descriptor server(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_in address {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<uint16_t>(value));
    if (server.value < 0 || bind(server.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        listen(server.value, 4) < 0)
    {
        std::perror("edge bench direct");
        return 1;
    }
    return serve_direct_clients(server.value, state_path, state);
}
