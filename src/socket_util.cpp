#include "socket_util.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

Fd::Fd(int fd) noexcept : fd_(fd) {}

Fd::~Fd() {
    reset();
}

Fd::Fd(Fd&& other) noexcept : fd_(other.release()) {}

Fd& Fd::operator=(Fd&& other) noexcept {
    if (this != &other) {
        reset(other.release());
    }
    return *this;
}

int Fd::get() const noexcept {
    return fd_;
}

int Fd::release() noexcept {
    const int released_fd = fd_;
    fd_ = -1;
    return released_fd;
}

void Fd::reset(int fd) noexcept {
    if (fd == fd_) {
        return;
    }
    if (fd_ >= 0) {
        const int close_result = ::close(fd_);
        (void)close_result;
        // Linux releases the descriptor even when close reports EINTR, so retrying
        // could accidentally close a different descriptor reused by another thread.
    }
    fd_ = fd;
}

bool sendAll(int fd, const char* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
        const ssize_t result = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (result > 0) {
            sent += static_cast<std::size_t>(result);
            continue;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

int makeListenSocket(int port) {
    if (port < 1 || port > 65535) {
        return -1;
    }

    Fd socket_fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (socket_fd.get() < 0) {
        return -1;
    }

    const int enabled = 1;
    if (::setsockopt(socket_fd.get(), SOL_SOCKET, SO_REUSEADDR, &enabled,
                     sizeof(enabled)) < 0) {
        return -1;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<std::uint16_t>(port));

    if (::bind(socket_fd.get(), reinterpret_cast<const sockaddr*>(&address),
               sizeof(address)) < 0) {
        return -1;
    }
    if (::listen(socket_fd.get(), SOMAXCONN) < 0) {
        return -1;
    }

    return socket_fd.release();
}

bool setSocketTimeouts(int fd, int send_timeout_sec, int recv_timeout_sec) {
    if (fd < 0) {
        return false;
    }

    timeval send_tv{};
    send_tv.tv_sec = send_timeout_sec;
    send_tv.tv_usec = 0;
    if (::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_tv, sizeof(send_tv)) < 0) {
        return false;
    }

    timeval recv_tv{};
    recv_tv.tv_sec = recv_timeout_sec;
    recv_tv.tv_usec = 0;
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &recv_tv, sizeof(recv_tv)) < 0) {
        return false;
    }

    return true;
}
