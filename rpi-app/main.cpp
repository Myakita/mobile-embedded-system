// Edge service: prints one telemetry line per CAN frame, and forwards LMash v1 frames read from a
// UART (the emulator's pty on a host, /dev/ttyS1 in the Yocto image) to the MQTT broker.
//   edge [<can-iface>] [--uart <device> --config <broker.conf>]
// With only --uart the CAN interface is skipped; with no arguments it is vcan0 as before.
#include "bench_envelope.hpp"
#include "bench_position.hpp"
#include "bench_temperature.hpp"
#include "broker_config.hpp"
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
// each accepted one to the UART in a K-1 frame. Only the main thread touches the UART: libmosquitto's
// thread queues messages, and the poll loop calls pump_commands() when the queue's fd is readable.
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
        const std::vector<std::string> filters = command_filters();
        if (!mqtt_.open(config_, std::chrono::seconds(10), filters))
        {
            std::fprintf(stderr, "edge: cannot connect to broker: %s\n", mqtt_.last_error().c_str());
            return false;
        }
        std::printf("edge: connected to %s:%u\n", config_.host.c_str(), static_cast<unsigned>(config_.port));
        if (!filters.empty())
        {
            std::printf("edge: taking commands for %s on %zu topic filters\n",
                        config_.serial.c_str(),
                        filters.size());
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
    int command_fd() const { return mqtt_.wake_fd(); }

    // Call when command_fd() is readable: every queued command is checked and, if accepted, written.
    bool pump_commands()
    {
        while (const auto message = mqtt_.next_message())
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

private:
    std::vector<std::string> command_filters() const
    {
        return config_.serial.empty() ? std::vector<std::string> {}
                                      : command_subscriptions(config_.topic_root, config_.serial);
    }

    void deliver(const MqttMessage& message)
    {
        const auto* data = reinterpret_cast<const uint8_t*>(message.payload.data());
        const AcceptedCommand command = accept_command(config_, message.topic, data, message.payload.size());
        if (!command.ok)
        {
            std::fprintf(stderr, "edge: dropped command: %s\n", command.reason.c_str());
            return;
        }
        const auto framed = uart_frame_encode(command.frame.data());
        std::size_t written = 0;
        while (written < framed.size())
        {
            const std::size_t count = uart_.write(framed.data() + written, framed.size() - written);
            if (count == 0)
            {
                std::fprintf(stderr, "edge: command not written to uart: %s\n", uart_.last_error().c_str());
                return;
            }
            written += count;
        }
        std::printf("edge: command to uart %zu bytes\n", LMASH_V1_SIZE);
        std::fflush(stdout);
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
        else if (!mqtt_.publish(topic, payload.data(), payload.size(), lmash_qos(frame)))
        {
            std::fprintf(stderr, "edge: publish failed: %s\n", mqtt_.last_error().c_str());
        }
        else
        {
            // 54 is the LMash frame, also when it travels sealed (envelope: 92 bytes).
            std::printf("edge: published %zu bytes to %s\n", LMASH_V1_SIZE, topic.c_str());
            std::fflush(stdout);
        }
    }

    UART uart_;
    Mqtt mqtt_;
    BrokerConfig config_;
    UartDeframer deframer_;
};

// One descriptor the loop waits on and what to do when it is readable; false ends the loop.
struct Source
{
    int fd;
    std::function<bool()> handle;
};

int run(CAN& can, UartForwarder& forwarder)
{
    std::vector<Source> sources;
    if (can.is_open())
    {
        sources.push_back({can.fd(), [&can] { return handle_can(can); }});
    }
    if (forwarder.is_open())
    {
        sources.push_back({forwarder.fd(), [&forwarder] { return forwarder.pump(); }});
        if (forwarder.takes_commands())
        {
            sources.push_back({forwarder.command_fd(), [&forwarder] { return forwarder.pump_commands(); }});
        }
    }
    std::vector<pollfd> fds;
    for (const Source& source : sources)
    {
        fds.push_back({source.fd, POLLIN, 0});
    }
    for (;;)
    {
        if (poll(fds.data(), static_cast<nfds_t>(fds.size()), -1) < 0)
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
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "--bench-replay-position") == 0)
    {
        return replay_bench_position(argv[2]);
    }
    if (argc == 3 && std::strcmp(argv[1], "--bench-verify-aead") == 0)
    {
        return verify_bench_envelopes(argv[2]);
    }
    if (argc == 4 && std::strcmp(argv[1], "--bench-temperature") == 0)
    {
        return run_bench_temperature(argv[2], argv[3]);
    }
    if (argc == 4 && std::strcmp(argv[1], "--bench-direct-temperature") == 0)
    {
        return run_bench_direct(argv[2], argv[3]);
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
