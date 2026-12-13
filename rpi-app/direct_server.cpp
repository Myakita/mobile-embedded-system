#include "direct_server.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace
{
constexpr std::size_t MAX_CLIENTS = 4;
constexpr int LISTEN_BACKLOG = 4;
constexpr std::size_t CHUNK_SIZE = 1024;
#ifdef MSG_NOSIGNAL
constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
constexpr int SEND_FLAGS = 0;
#endif

// Non-blocking, close-on-exec: every socket of the server gets both.
bool prepare_fd(int fd)
{
    const int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}
} // namespace

bool DirectServer::open(const std::string& address, uint16_t port)
{
    close();
    last_error_.clear();
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1)
    {
        last_error_ = "bad IPv4 address: " + address;
        return false;
    }
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        last_error_ = std::strerror(errno);
        return false;
    }
    const int one = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 || !prepare_fd(fd) ||
        bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(fd, LISTEN_BACKLOG) != 0)
    {
        last_error_ = std::strerror(errno);
        ::close(fd);
        return false;
    }
    sockaddr_in bound {};
    socklen_t length = sizeof(bound);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &length) != 0)
    {
        last_error_ = std::strerror(errno);
        ::close(fd);
        return false;
    }
    listen_fd_ = fd;
    port_ = ntohs(bound.sin_port);
    return true;
}

void DirectServer::close()
{
    for (const Client& client : clients_)
    {
        ::close(client.fd);
    }
    clients_.clear();
    if (listen_fd_ >= 0)
    {
        ::close(listen_fd_);
    }
    listen_fd_ = -1;
    port_ = 0;
}

void DirectServer::append_fds(std::vector<pollfd>& fds) const
{
    if (!is_open())
    {
        return;
    }
    fds.push_back(pollfd {listen_fd_, POLLIN, 0});
    for (const Client& client : clients_)
    {
        fds.push_back(pollfd {client.fd, POLLIN, 0});
    }
}

void DirectServer::service(const pollfd* fds,
                           std::size_t count,
                           const std::function<bool(const std::vector<uint8_t>&)>& on_body)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        if (fds[i].revents == 0 || !is_open())
        {
            continue;
        }
        if (fds[i].fd == listen_fd_)
        {
            accept_client();
            continue;
        }
        const std::size_t index = client_index(fds[i].fd);
        if (index < clients_.size())
        {
            read_client(index, on_body);
        }
    }
}

std::size_t DirectServer::broadcast(const std::vector<uint8_t>& body)
{
    const auto frame = direct_frame(body.data(), body.size());
    std::size_t delivered = 0;
    std::size_t index = 0;
    while (index < clients_.size())
    {
        const ssize_t sent = send(clients_[index].fd, frame.data(), frame.size(), SEND_FLAGS);
        if (sent == static_cast<ssize_t>(frame.size()))
        {
            ++delivered;
            ++index;
        }
        else
        {
            drop_client(index, "eof");
        }
    }
    return delivered;
}

void DirectServer::accept_client()
{
    const int fd = accept(listen_fd_, nullptr, nullptr);
    if (fd < 0)
    {
        return;
    }
    if (clients_.size() >= MAX_CLIENTS)
    {
        ::close(fd);
        return;
    }
    if (!prepare_fd(fd))
    {
        ::close(fd);
        return;
    }
    Client client;
    client.fd = fd;
    clients_.push_back(client);
    std::printf("edge: direct client connected\n");
    std::fflush(stdout);
}

void DirectServer::read_client(std::size_t index,
                               const std::function<bool(const std::vector<uint8_t>&)>& on_body)
{
    uint8_t chunk[CHUNK_SIZE];
    const ssize_t received = recv(clients_[index].fd, chunk, sizeof(chunk), 0);
    if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
    {
        return;
    }
    if (received <= 0)
    {
        drop_client(index, "eof");
        return;
    }
    clients_[index].deframer.feed(chunk, static_cast<std::size_t>(received));
    std::vector<uint8_t> body;
    while (clients_[index].deframer.next(body))
    {
        if (!on_body(body))
        {
            drop_client(index, "rejected");
            return;
        }
    }
    const DirectFrameError error = clients_[index].deframer.error();
    if (error != DirectFrameError::None)
    {
        drop_client(index, direct_error_name(error));
    }
}

void DirectServer::drop_client(std::size_t index, const char* reason)
{
    ::close(clients_[index].fd);
    clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(index));
    std::printf("edge: direct client closed: %s\n", reason);
    std::fflush(stdout);
}

std::size_t DirectServer::client_index(int fd) const
{
    for (std::size_t i = 0; i < clients_.size(); ++i)
    {
        if (clients_[i].fd == fd)
        {
            return i;
        }
    }
    return clients_.size();
}
