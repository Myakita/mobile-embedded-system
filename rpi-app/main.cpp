// Edge service: prints one telemetry line per CAN frame, and forwards LMash v1 frames read from a
// UART (the emulator's pty on a host, /dev/ttyS1 in the Yocto image) to the MQTT broker.
//   edge [<can-iface>] [--uart <device> --config <broker.conf>]
// With only --uart the CAN interface is skipped; with no arguments it is vcan0 as before.
#include "bench_config.hpp"
#include "bench_envelope.hpp"
#include "bench_position.hpp"
#include "bench_temperature.hpp"
#include "broker_config.hpp"
#include "broker_link.hpp"
#include "config_msg.hpp"
#include "dedup.hpp"
#include "direct_server.hpp"
#include "interface/can.hpp"
#include "interface/uart.hpp"
#include "link.hpp"
#include "lmash.hpp"
#include "mqtt.hpp"
#include "telemetry.hpp"
#include "uart_framing.hpp"

#include <poll.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace
{
struct Options
{
    bool use_can {true};
    std::string can_interface;
    std::string uart_device;
    std::string config_path;
};

bool parse_options(int argc, char** argv, Options& options)
{
    bool can_named = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if ((arg == "--uart" || arg == "--config") && i + 1 < argc)
        {
            (arg == "--uart" ? options.uart_device : options.config_path) = argv[++i];
        }
        else if (!arg.empty() && arg[0] != '-' && !can_named)
        {
            options.can_interface = arg;
            can_named = true;
        }
        else
        {
            std::fprintf(stderr, "edge: unexpected argument '%s'\n", arg.c_str());
            return false;
        }
    }
    if (options.uart_device.empty() != options.config_path.empty())
    {
        std::fprintf(stderr, "edge: --uart and --config go together\n");
        return false;
    }
    options.use_can = can_named || options.uart_device.empty();
    return true;
}

bool open_can(CAN& can, const Options& options)
{
    CANConfig config;
    if (!options.can_interface.empty())
    {
        config.interface = options.can_interface;
    }
    if (!can.open(config))
    {
        std::fprintf(
            stderr, "edge: cannot open %s: %s\n", config.interface.c_str(), can.last_error().c_str());
        return false;
    }
    // image.yml waits for this line in the QEMU boot log; keep the wording in sync.
    std::printf("edge: listening on %s\n", config.interface.c_str());
    std::fflush(stdout);
    return true;
}

bool handle_can(CAN& can)
{
    CANFrame frame;
    if (!can.read(frame))
    {
        std::fprintf(stderr, "edge: read failed: %s\n", can.last_error().c_str());
        return false;
    }
    std::puts(to_telemetry_line(frame).c_str());
    std::fflush(stdout);
    return true;
}

// Takes LMash v1 payloads out of the framed UART stream (K-1, uart_framing.hpp) and publishes each
// one to the topic its header names: unchanged, or sealed in an envelope when edge.conf has a key. A
// bad frame is logged and skipped; the search resumes at the next byte, so the frames after it still
// arrive. With `serial` in edge.conf it also takes commands off the broker (accept_command) and writes
// each accepted one to the UART in a K-1 frame, and config requests (K-4, config_msg.hpp) on
// <prefix>/config/to/<serial>/from/+, which it answers and stores. Only the main thread touches the
// UART: libmosquitto's thread queues messages, and the poll loop calls pump_commands() when the queue's
// fd is readable.
class UartForwarder
{
public:
    bool open(const Options& options)
    {
        std::string error;
        if (!load_broker_config(options.config_path, config_, error))
        {
            std::fprintf(stderr, "edge: %s\n", error.c_str());
            return false;
        }
        std::vector<std::string> filters = command_filters();
        const std::vector<std::string> configs = config_filters();
        filters.insert(filters.end(), configs.begin(), configs.end());
        if (takes_commands())
        {
            start_config();
        }
        if (!open_broker(filters) || !open_direct())
        {
            return false;
        }
        if (!uart_.open(options.uart_device, 115200))
        {
            std::fprintf(stderr,
                         "edge: cannot open %s: %s\n",
                         options.uart_device.c_str(),
                         uart_.last_error().c_str());
            return false;
        }
        std::printf("edge: reading frames from %s\n", options.uart_device.c_str());
        std::fflush(stdout);
        return true;
    }

    bool is_open() const { return uart_.is_open(); }
    int fd() const { return uart_.fd(); }
    bool takes_commands() const { return !config_.serial.empty(); }
    int command_fd() const { return link_.wake_fd(); }

    // Call when command_fd() is readable: every queued command is checked and, if accepted, written.
    bool pump_commands()
    {
        while (const auto message = link_.next_message())
        {
            deliver(*message);
        }
        return true;
    }

    // Call when fd() is readable. False once the UART is gone.
    bool pump()
    {
        uint8_t buffer[256];
        const std::size_t count = uart_.read(buffer, sizeof buffer);
        if (count == 0)
        {
            std::fprintf(stderr,
                         "edge: uart %s: %s\n",
                         uart_.device().c_str(),
                         uart_.last_error().empty() ? "closed" : uart_.last_error().c_str());
            return false;
        }
        for (const UartDeframer::Item& item : deframer_.feed(buffer, count))
        {
            if (item.status == UartDeframer::Status::Ok)
            {
                forward(item.payload.data());
            }
            else
            {
                std::fprintf(stderr,
                             "edge: uart: dropped %s, resyncing\n",
                             item.status == UartDeframer::Status::BadCrc ? "BAD_CRC" : "BAD_LENGTH");
            }
        }
        return true;
    }

    // The direct channel's descriptors, added to the poll array of the run loop.
    void add_fds(std::vector<pollfd>& fds) const
    {
        if (direct_.is_open())
        {
            direct_.append_fds(fds);
        }
    }

    // Call with the poll array after poll(): accepts direct clients and reads their bodies.
    void service(const pollfd* fds, std::size_t count)
    {
        if (direct_.is_open())
        {
            direct_.service(
                fds, count, [this](const std::vector<uint8_t>& body) { return direct_body(body); });
        }
    }

    // Call once per poll round: retries the broker session and moves its path when it is down.
    void tick() { link_.tick(std::chrono::steady_clock::now()); }

private:
    // Connects to the broker. When it cannot be reached and a direct channel is configured, the edge goes on
    // with the direct channel only and keeps retrying the broker in tick(); otherwise it fails.
    bool open_broker(const std::vector<std::string>& filters)
    {
        if (link_.open(config_, std::chrono::seconds(10), filters))
        {
            std::printf(
                "edge: connected to %s:%u\n", link_.host().c_str(), static_cast<unsigned>(link_.port()));
            const std::size_t commands = command_filters().size();
            if (commands > 0)
            {
                std::printf(
                    "edge: taking commands for %s on %zu topic filters\n", config_.serial.c_str(), commands);
                std::printf("edge: taking config for %s on %zu topic filters\n",
                            config_.serial.c_str(),
                            config_filters().size());
            }
            return true;
        }
        if (config_.direct_port == 0)
        {
            std::fprintf(stderr, "edge: cannot connect to broker: %s\n", link_.last_error().c_str());
            return false;
        }
        std::fprintf(
            stderr, "edge: broker not reachable: %s; direct channel only\n", link_.last_error().c_str());
        link_.keep_retrying();
        return true;
    }

    // Opens the direct channel's listener; direct_port 0 in the config means there is no direct channel.
    bool open_direct()
    {
        if (config_.direct_port == 0)
        {
            return true;
        }
        if (!direct_.open(config_.direct_host, config_.direct_port))
        {
            std::fprintf(stderr,
                         "edge: cannot listen on %s:%u: %s\n",
                         config_.direct_host.c_str(),
                         static_cast<unsigned>(config_.direct_port),
                         direct_.last_error().c_str());
            return false;
        }
        std::printf("edge: direct listening on %s:%u\n",
                    config_.direct_host.c_str(),
                    static_cast<unsigned>(config_.direct_port));
        std::fflush(stdout);
        return true;
    }

    std::vector<std::string> command_filters() const
    {
        return config_.serial.empty() ? std::vector<std::string> {}
                                      : command_subscriptions(config_.topic_root, config_.serial);
    }

    std::vector<std::string> config_filters() const
    {
        return config_.serial.empty() ? std::vector<std::string> {}
                                      : config_subscriptions(config_.topic_root, config_.serial);
    }

    // Reads who may send config messages and the saved config state; a damaged state file is logged and
    // read as version 0 (the next accepted request rewrites it).
    void start_config()
    {
        config_parse_serial(config_.serial, device_serial_);
        admin_numbers_.clear();
        for (const std::string& admin : config_.admins)
        {
            uint64_t number = 0;
            if (config_parse_serial(admin, number))
            {
                admin_numbers_.push_back(number);
            }
        }
        std::string error;
        if (!config_.state_path.empty() && !load_config_state(config_.state_path, config_state_, error))
        {
            std::fprintf(stderr, "edge: config state: %s, starting at version 0\n", error.c_str());
        }
        std::printf("edge: config state version %u\n", static_cast<unsigned>(config_state_.applied_version));
    }

    bool save_config(uint32_t version, const std::string& config_json) const
    {
        return config_.state_path.empty() || save_config_state(config_.state_path, version, config_json);
    }

    // K-4 (config_msg.hpp): the body is plain JSON, also when key= is set. Replies go to the sender at
    // <prefix>/config/to/<client>/from/<device> with QoS 1.
    void handle_config_message(const MqttMessage& message)
    {
        const ConfigOutcome outcome = handle_config(device_serial_,
                                                    admin_numbers_,
                                                    config_state_,
                                                    message.payload,
                                                    [this](uint32_t version, const std::string& json)
                                                    { return save_config(version, json); });
        if (!outcome.reply)
        {
            std::printf("edge: config ignored\n");
            std::fprintf(stderr, "edge: config: %s\n", outcome.log.c_str());
        }
        else
        {
            std::printf("edge: config %s\n", outcome.log.c_str());
            reply_config(message.topic, outcome);
        }
        std::fflush(stdout);
    }

    void reply_config(const std::string& request_topic, const ConfigOutcome& outcome)
    {
        const std::string topic = config_reply_topic(request_topic, outcome.client, config_.serial);
        const auto* data = reinterpret_cast<const uint8_t*>(outcome.reply->data());
        if (topic.empty())
        {
            std::fprintf(stderr, "edge: config reply not sent: the request names no client\n");
        }
        else if (!link_.publish(topic, data, outcome.reply->size(), 1))
        {
            std::fprintf(stderr, "edge: config reply not sent: %s\n", link_.last_error().c_str());
        }
    }

    void deliver(const MqttMessage& message)
    {
        if (message.topic.find("/config/to/") != std::string::npos)
        {
            handle_config_message(message);
            return;
        }
        const auto* data = reinterpret_cast<const uint8_t*>(message.payload.data());
        const AcceptedCommand command = accept_command(config_, message.topic, data, message.payload.size());
        if (!command.ok)
        {
            std::fprintf(stderr, "edge: dropped command: %s\n", command.reason.c_str());
            return;
        }
        if (!seen_.insert(lmash_source(command.frame.data()), lmash_sequence(command.frame.data())))
        {
            std::fprintf(stderr, "edge: dropped command: duplicate\n");
            return;
        }
        if (write_command(command.frame.data()))
        {
            std::printf("edge: command to uart %zu bytes\n", LMASH_V1_SIZE);
            std::fflush(stdout);
        }
    }

    // Writes one LMash frame to the UART in a K-1 frame. False when the UART takes nothing; the reason is
    // logged.
    bool write_command(const uint8_t* frame)
    {
        const auto framed = uart_frame_encode(frame);
        std::size_t written = 0;
        while (written < framed.size())
        {
            const std::size_t count = uart_.write(framed.data() + written, framed.size() - written);
            if (count == 0)
            {
                std::fprintf(stderr, "edge: command not written to uart: %s\n", uart_.last_error().c_str());
                return false;
            }
            written += count;
        }
        return true;
    }

    // One body from the direct channel (direct-v1.md), checked like a broker command and deduplicated against
    // the broker's copies. False closes the client that sent it; a failed UART write does not.
    bool direct_body(const std::vector<uint8_t>& body)
    {
        const AcceptedCommand command = accept_direct_command(config_, body.data(), body.size());
        if (!command.ok)
        {
            std::fprintf(stderr, "edge: dropped direct command: %s\n", command.reason.c_str());
            return false;
        }
        if (!seen_.insert(lmash_source(command.frame.data()), lmash_sequence(command.frame.data())))
        {
            std::fprintf(stderr, "edge: dropped direct command: duplicate\n");
            return true;
        }
        if (write_command(command.frame.data()))
        {
            std::printf("edge: direct command to uart %zu bytes\n", LMASH_V1_SIZE);
            std::fflush(stdout);
        }
        return true;
    }

    void forward(const uint8_t* frame)
    {
        std::string topic;
        std::string error;
        if (!lmash_topic(config_.topic_root, frame, LMASH_V1_SIZE, topic, error))
        {
            std::fprintf(stderr, "edge: dropped frame: %s\n", error.c_str());
        }
        else if (config_.publish_topics.count(topic) == 0)
        {
            std::fprintf(stderr, "edge: dropped frame: publish topic is not assigned to this device\n");
        }
        else
        {
            if (direct_.is_open())
            {
                std::vector<uint8_t> body;
                if (protect_direct_frame(config_, frame, body) && direct_.broadcast(body) > 0)
                {
                    std::printf("edge: direct sent %zu bytes\n", LMASH_V1_SIZE);
                    std::fflush(stdout);
                }
            }
            publish(topic, frame);
        }
    }

    void publish(const std::string& topic, const uint8_t* frame)
    {
        std::vector<uint8_t> payload;
        if (!protect_frame(config_, topic, frame, payload))
        {
            std::fprintf(stderr, "edge: dropped frame: cannot seal it for %s\n", topic.c_str());
        }
        else if (!link_.publish(topic, payload.data(), payload.size(), lmash_qos(frame)))
        {
            std::fprintf(stderr, "edge: publish failed: %s\n", link_.last_error().c_str());
        }
        else
        {
            // 54 is the LMash frame, also when it travels sealed (envelope: 92 bytes).
            std::printf("edge: published %zu bytes to %s\n", LMASH_V1_SIZE, topic.c_str());
            std::fflush(stdout);
        }
    }

    UART uart_;
    BrokerLink link_;
    DirectServer direct_;
    SeenMessages seen_;
    BrokerConfig config_;
    UartDeframer deframer_;
    ConfigState config_state_;
    std::vector<uint64_t> admin_numbers_;
    uint64_t device_serial_ {0};
};

// One descriptor the loop waits on and what to do when it is readable; false ends the loop.
struct Source
{
    int fd;
    std::function<bool()> handle;
};

// The descriptors that are open this round: CAN, the UART, and the broker's wake fd when it is open.
std::vector<Source> collect_sources(CAN& can, UartForwarder& forwarder)
{
    std::vector<Source> sources;
    if (can.is_open())
    {
        sources.push_back({can.fd(), [&can] { return handle_can(can); }});
    }
    if (forwarder.is_open())
    {
        sources.push_back({forwarder.fd(), [&forwarder] { return forwarder.pump(); }});
        if (forwarder.takes_commands() && forwarder.command_fd() >= 0)
        {
            sources.push_back({forwarder.command_fd(), [&forwarder] { return forwarder.pump_commands(); }});
        }
    }
    return sources;
}

int run(CAN& can, UartForwarder& forwarder)
{
    for (;;)
    {
        // Rebuilt every round: the broker's wake fd and the direct clients come and go.
        const std::vector<Source> sources = collect_sources(can, forwarder);
        std::vector<pollfd> fds;
        for (const Source& source : sources)
        {
            fds.push_back({source.fd, POLLIN, 0});
        }
        if (forwarder.is_open())
        {
            forwarder.add_fds(fds);
        }
        // The timeout lets tick() run when nothing arrives; a return of 0 is not an error.
        if (poll(fds.data(), static_cast<nfds_t>(fds.size()), 1000) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            std::fprintf(stderr, "edge: poll failed: %s\n", std::strerror(errno));
            return 1;
        }
        for (std::size_t i = 0; i < sources.size(); ++i)
        {
            if (fds[i].revents != 0 && !sources[i].handle())
            {
                return 1;
            }
        }
        if (forwarder.is_open())
        {
            forwarder.service(fds.data(), fds.size());
            forwarder.tick();
        }
    }
}
// `edge --bench-<name> <args>`: true when argv names a bench mode, `status` is then its exit code.
bool run_bench_mode(int argc, char** argv, int& status)
{
    if (argc == 3)
    {
        const std::string flag = argv[1];
        if (flag == "--bench-replay-position")
        {
            status = replay_bench_position(argv[2]);
        }
        else if (flag == "--bench-verify-aead")
        {
            status = verify_bench_envelopes(argv[2]);
        }
        else if (flag == "--bench-config")
        {
            status = run_bench_config(argv[2]);
        }
        else
        {
            return false;
        }
        return true;
    }
    if (argc == 4 && std::strcmp(argv[1], "--bench-temperature") == 0)
    {
        status = run_bench_temperature(argv[2], argv[3]);
        return true;
    }
    if (argc == 4 && std::strcmp(argv[1], "--bench-direct-temperature") == 0)
    {
        status = run_bench_direct(argv[2], argv[3]);
        return true;
    }
    return false;
}
} // namespace

int main(int argc, char** argv)
{
    int bench_status = 0;
    if (run_bench_mode(argc, argv, bench_status))
    {
        return bench_status;
    }

    Options options;
    if (!parse_options(argc, argv, options))
    {
        std::fprintf(stderr, "usage: edge [<can-iface>] [--uart <device> --config <broker.conf>]\n");
        return 2;
    }

    CAN can;
    UartForwarder forwarder;
    if (options.use_can && !open_can(can, options))
    {
        return 1;
    }
    if (!options.uart_device.empty() && !forwarder.open(options))
    {
        return 1;
    }
    return run(can, forwarder);
}
