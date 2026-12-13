#pragma once

#include "direct_framing.hpp"

#include <poll.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// TCP server of the direct channel (protocol/spec/direct-v1.md): IPv4, up to four clients, each with its
// own DirectDeframer. It does not poll by itself: the caller collects append_fds() into its poll() and
// hands the result back to service(). A client that breaks the framing, is rejected by on_body, or goes
// away is closed without a reply, with a line on stdout saying why.
class DirectServer
{
public:
    DirectServer() = default;
    ~DirectServer() { close(); }

    // Callbacks and the poll array refer to this object; it must not move.
    DirectServer(const DirectServer&) = delete;
    DirectServer& operator=(const DirectServer&) = delete;
    DirectServer(DirectServer&&) = delete;
    DirectServer& operator=(DirectServer&&) = delete;

    // IPv4 address, SO_REUSEADDR, non-blocking, listening. Port 0 takes any free port (see port()).
    bool open(const std::string& address, uint16_t port);
    void close();
    bool is_open() const { return listen_fd_ >= 0; }
    // The port actually bound (getsockname), 0 when closed.
    uint16_t port() const { return port_; }
    const std::string& last_error() const { return last_error_; }

    // Adds the listening socket and every client, events = POLLIN.
    void append_fds(std::vector<pollfd>& fds) const;
    // For each fd of the array with revents != 0 that belongs to this server: accept, or read a client
    // and hand each complete body to on_body. on_body returning false closes that client.
    void service(const pollfd* fds,
                 std::size_t count,
                 const std::function<bool(const std::vector<uint8_t>&)>& on_body);
    // Sends direct_frame(body) to every client; a client that does not take the whole frame is closed.
    // Returns the number of clients that got the frame.
    std::size_t broadcast(const std::vector<uint8_t>& body);

private:
    struct Client
    {
        int fd {-1};
        DirectDeframer deframer;
    };

    void accept_client();
    void read_client(std::size_t index, const std::function<bool(const std::vector<uint8_t>&)>& on_body);
    void drop_client(std::size_t index, const char* reason);
    std::size_t client_index(int fd) const;

    int listen_fd_ {-1};
    uint16_t port_ {0};
    std::string last_error_;
    std::vector<Client> clients_;
};
