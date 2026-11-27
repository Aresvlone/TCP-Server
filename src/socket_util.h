#pragma once

#include <cstddef>

class Fd {
public:
    explicit Fd(int fd = -1) noexcept;
    ~Fd();

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    Fd(Fd&& other) noexcept;
    Fd& operator=(Fd&& other) noexcept;

    int get() const noexcept;
    int release() noexcept;
    void reset(int fd = -1) noexcept;

private:
    int fd_;
};

// Sends every byte or reports the first non-interrupted send failure.
bool sendAll(int fd, const char* data, std::size_t len);

// Creates a TCP socket ready to accept connections, or returns -1 on failure.
int makeListenSocket(int port);

// Sets send and receive timeouts on a socket (in seconds).
bool setSocketTimeouts(int fd, int send_timeout_sec, int recv_timeout_sec);
