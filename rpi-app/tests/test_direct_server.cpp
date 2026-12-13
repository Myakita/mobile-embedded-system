// Direct server (protocol/spec/direct-v1.md) over loopback: framing in one send and in pieces, the client
// lifetime (an accepted body, EOF), the four-client limit, broadcast to several clients, the open failures,
// and a port that is bound again after the server has closed first. Each case opens its own server on its
// own port.
#include "../direct_server.hpp"
#include "ut.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace
{
using BodyHandler = std::function<bool(const std::vector<uint8_t>&)>;

// Blocking client on loopback; reads give up after one second instead of hanging a failing test.
int connect_to(uint16_t port)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    const timeval timeout {1, 0};
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0)
    {
        ::close(fd);
        return -1;
    }
    return fd;
}

void send_bytes(int fd, const std::vector<uint8_t>& bytes)
{
    CHECK(send(fd, bytes.data(), bytes.size(), 0) == static_cast<ssize_t>(bytes.size()));
}

// Reads exactly n bytes, or fewer if the connection ends first.
std::vector<uint8_t> recv_bytes(int fd, std::size_t n)
{
    std::vector<uint8_t> out(n);
    std::size_t got = 0;
    while (got < n)
    {
        const ssize_t received = recv(fd, out.data() + got, n - got, 0);
        if (received <= 0)
        {
            break;
        }
        got += static_cast<std::size_t>(received);
    }
    out.resize(got);
    return out;
}

// True only when the server closed the connection (recv returns 0), not on a timeout.
bool peer_closed(int fd)
{
    uint8_t byte = 0;
    return recv(fd, &byte, 1, 0) == 0;
}

// The bytes a client puts on the wire for one 92-byte body: big-endian length 0x005C, then the body.
std::vector<uint8_t> wire_92(const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> wire {0x00, 0x5C};
    wire.insert(wire.end(), body.begin(), body.end());
    return wire;
}

std::vector<uint8_t> make_body(std::size_t size, uint8_t shift = 0)
{
    std::vector<uint8_t> body(size);
    for (std::size_t i = 0; i < size; ++i)
    {
        body[i] = static_cast<uint8_t>(i * 7 + 1 + shift);
    }
    return body;
}

// One round of the caller's loop: collect the descriptors, poll them, hand the result to service().
void pump(DirectServer& server, const BodyHandler& on_body)
{
    std::vector<pollfd> fds;
    server.append_fds(fds);
    CHECK(poll(fds.data(), fds.size(), 1000) > 0);
    server.service(fds.data(), fds.size(), on_body);
}

// The same round with a 100 ms wait and no check: for steps where the server may still have nothing to do.
void pump_briefly(DirectServer& server, const BodyHandler& on_body)
{
    std::vector<pollfd> fds;
    server.append_fds(fds);
    poll(fds.data(), fds.size(), 100);
    server.service(fds.data(), fds.size(), on_body);
}

// Connects a client and runs one pump, which accepts it.
int accepted_client(DirectServer& server, const BodyHandler& on_body)
{
    const int client = connect_to(server.port());
    CHECK(client >= 0);
    pump(server, on_body);
    return client;
}

// Handler that appends every body to `bodies` and keeps the client.
BodyHandler collect_into(std::vector<std::vector<uint8_t>>& bodies)
{
    return [&bodies](const std::vector<uint8_t>& body)
    {
        bodies.push_back(body);
        return true;
    };
}

void body_of_92_reaches_on_body()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const int client = connect_to(server.port());
    CHECK(client >= 0);
    std::vector<std::vector<uint8_t>> bodies;
    const BodyHandler keep = collect_into(bodies);
    pump(server, keep); // accepts the client
    const auto body = make_body(92);
    send_bytes(client, {0x00, 0x5C});
    send_bytes(client, body);
    pump(server, keep);
    CHECK_EQ(bodies.size(), std::size_t(1));
    CHECK(bodies.size() == 1 && bodies.front() == body);
    ::close(client);
}

void whole_frame_in_one_send()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    std::vector<std::vector<uint8_t>> bodies;
    const BodyHandler keep = collect_into(bodies);
    const int client = accepted_client(server, keep);
    const auto body = make_body(92);
    send_bytes(client, wire_92(body));
    pump(server, keep);
    CHECK_EQ(bodies.size(), std::size_t(1));
    CHECK(bodies.size() == 1 && bodies.front() == body);
    ::close(client);
}

void frame_byte_by_byte()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    std::vector<std::vector<uint8_t>> bodies;
    const BodyHandler keep = collect_into(bodies);
    const int client = accepted_client(server, keep);
    const auto body = make_body(92);
    const auto wire = wire_92(body);
    for (std::size_t i = 0; i < wire.size(); ++i)
    {
        send_bytes(client, {wire[i]});
        pump_briefly(server, keep);
        if (i + 1 < wire.size())
        {
            CHECK(bodies.empty());
        }
    }
    CHECK_EQ(bodies.size(), std::size_t(1));
    CHECK(bodies.size() == 1 && bodies.front() == body);
    ::close(client);
}

void two_frames_in_one_send()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    std::vector<std::vector<uint8_t>> bodies;
    const BodyHandler keep = collect_into(bodies);
    const int client = accepted_client(server, keep);
    const auto first = make_body(92);
    const auto second = make_body(92, 3);
    auto wire = wire_92(first);
    const auto next = wire_92(second);
    wire.insert(wire.end(), next.begin(), next.end());
    CHECK_EQ(wire.size(), std::size_t(188));
    send_bytes(client, wire);
    pump(server, keep);
    CHECK_EQ(bodies.size(), std::size_t(2));
    CHECK(bodies.size() == 2 && bodies[0] == first && bodies[1] == second);
    CHECK_EQ(server.broadcast(make_body(92)), std::size_t(1));
    CHECK(recv_bytes(client, 94).size() == 94); // the client is still connected
    ::close(client);
}

void client_survives_accepted_body()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    std::vector<std::vector<uint8_t>> bodies;
    const BodyHandler keep = collect_into(bodies);
    const int client = accepted_client(server, keep);
    const auto first = make_body(92);
    const auto second = make_body(92, 5);
    send_bytes(client, wire_92(first));
    pump(server, keep);
    CHECK_EQ(bodies.size(), std::size_t(1));
    send_bytes(client, wire_92(second));
    pump(server, keep);
    CHECK_EQ(bodies.size(), std::size_t(2));
    CHECK(bodies.size() == 2 && bodies[1] == second);
    ::close(client);
}

void client_eof_is_dropped()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const BodyHandler ignore = [](const std::vector<uint8_t>&) { return true; };
    const int client = accepted_client(server, ignore);
    ::close(client);
    pump(server, ignore); // the EOF is read, the client is dropped
    CHECK_EQ(server.broadcast(make_body(92)), std::size_t(0));
}

void fifth_client_is_closed()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const BodyHandler ignore = [](const std::vector<uint8_t>&) { return true; };
    std::vector<int> clients;
    for (int i = 0; i < 4; ++i)
    {
        clients.push_back(accepted_client(server, ignore));
    }
    const int fifth = accepted_client(server, ignore);
    CHECK(peer_closed(fifth));
    CHECK_EQ(server.broadcast(make_body(92)), std::size_t(4));
    ::close(fifth);
    for (const int client : clients)
    {
        ::close(client);
    }
}

void broadcast_two_clients()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const BodyHandler ignore = [](const std::vector<uint8_t>&) { return true; };
    const int first = accepted_client(server, ignore);
    const int second = accepted_client(server, ignore);
    const auto body = make_body(92);
    CHECK_EQ(server.broadcast(body), std::size_t(2));
    const auto expected = wire_92(body);
    CHECK(recv_bytes(first, 94) == expected);
    CHECK(recv_bytes(second, 94) == expected);
    ::close(first);
    ::close(second);
}

void broadcast_writes_direct_frame()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const int client = connect_to(server.port());
    CHECK(client >= 0);
    const BodyHandler ignore = [](const std::vector<uint8_t>&) { return true; };
    pump(server, ignore); // accepts the client
    const auto body = make_body(92);
    CHECK_EQ(server.broadcast(body), std::size_t(1));
    const auto reply = recv_bytes(client, 94);
    CHECK(reply.size() == 94 && reply[0] == 0x00 && reply[1] == 0x5C);
    CHECK(reply == direct_frame(body.data(), body.size()));
    ::close(client);
}

void length_54_closes_client()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const int client = connect_to(server.port());
    CHECK(client >= 0);
    int calls = 0;
    const BodyHandler count = [&calls](const std::vector<uint8_t>&)
    {
        ++calls;
        return true;
    };
    pump(server, count); // accepts the client
    send_bytes(client, {0x00, 0x36});
    send_bytes(client, make_body(54));
    pump(server, count);
    CHECK_EQ(calls, 0);
    CHECK(peer_closed(client));
    ::close(client);
}

void rejected_body_closes_client()
{
    DirectServer server;
    CHECK(server.open("127.0.0.1", 0));
    const int client = connect_to(server.port());
    CHECK(client >= 0);
    int calls = 0;
    const BodyHandler reject = [&calls](const std::vector<uint8_t>&)
    {
        ++calls;
        return false;
    };
    pump(server, reject); // accepts the client
    send_bytes(client, {0x00, 0x5C});
    send_bytes(client, make_body(92));
    pump(server, reject);
    CHECK_EQ(calls, 1);
    CHECK(peer_closed(client));
    ::close(client);
}

void bad_address_is_refused()
{
    DirectServer server;
    CHECK(!server.open("nope", 0));
    CHECK(!server.last_error().empty());
    CHECK(!server.is_open());
}

void busy_port_is_refused()
{
    DirectServer busy;
    CHECK(busy.open("127.0.0.1", 0));
    DirectServer second;
    CHECK(!second.open("127.0.0.1", busy.port()));
    CHECK(!second.last_error().empty());
    CHECK(!second.is_open());
}

// The server closes first, so its side of the connection is the one that stays behind. Without
// SO_REUSEADDR the second bind fails while that connection still holds the port.
void port_can_be_bound_again_after_close()
{
    DirectServer first;
    CHECK(first.open("127.0.0.1", 0));
    const uint16_t port = first.port();
    CHECK(port != 0);
    const BodyHandler ignore = [](const std::vector<uint8_t>&) { return true; };
    const int client = accepted_client(first, ignore);
    first.close();
    CHECK(!first.is_open());
    DirectServer second;
    CHECK(second.open("127.0.0.1", port));
    CHECK_EQ(second.port(), port);
    ::close(client);
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"body_of_92_reaches_on_body", body_of_92_reaches_on_body},
        {"whole_frame_in_one_send", whole_frame_in_one_send},
        {"frame_byte_by_byte", frame_byte_by_byte},
        {"two_frames_in_one_send", two_frames_in_one_send},
        {"client_survives_accepted_body", client_survives_accepted_body},
        {"client_eof_is_dropped", client_eof_is_dropped},
        {"fifth_client_is_closed", fifth_client_is_closed},
        {"broadcast_two_clients", broadcast_two_clients},
        {"broadcast_writes_direct_frame", broadcast_writes_direct_frame},
        {"length_54_closes_client", length_54_closes_client},
        {"rejected_body_closes_client", rejected_body_closes_client},
        {"bad_address_is_refused", bad_address_is_refused},
        {"busy_port_is_refused", busy_port_is_refused},
        {"port_can_be_bound_again_after_close", port_can_be_bound_again_after_close},
    };
    return ut::run(cases);
}
