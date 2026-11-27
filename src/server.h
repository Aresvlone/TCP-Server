#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "socket_util.h"

constexpr std::size_t kMaxNickLength = 32;
constexpr int kDefaultSendTimeoutSeconds = 5;
constexpr int kDefaultRecvTimeoutSeconds = 60;

class Client {
public:
    Client(int fd, std::string nick);
    ~Client();

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    int fd() const noexcept;
    std::string nick() const;
    void setNick(const std::string& nick);

    bool sendFrame(const std::string& frame);
    void closeSocket();
    bool isClosed() const;

private:
    Fd fd_;
    mutable std::mutex meta_mutex_;
    std::string nick_;
    std::mutex send_mutex_;
    std::atomic<bool> closed_{false};
};

class ClientRegistry {
public:
    using ClientInfo = Client;
    static constexpr std::size_t kDefaultMaxClients = 1024;

    explicit ClientRegistry(std::size_t max_clients = kDefaultMaxClients);

    std::shared_ptr<Client> add(int fd);
    void remove(int fd);
    void remove(const std::shared_ptr<Client>& client);
    bool setNick(int fd, const std::string& nick);
    std::vector<std::shared_ptr<Client>> snapshotExcept(int fd) const;
    std::shared_ptr<Client> findClientByNick(const std::string& nick) const;
    std::optional<int> findFdByNick(const std::string& nick) const;
    std::size_t clientCount() const;
    void shutdownAll();

private:
    bool isNickTakenLocked(const std::string& nick, int exclude_fd) const;

    mutable std::mutex mutex_;
    std::size_t max_clients_;
    std::map<int, std::shared_ptr<Client>> clients_;
};

// Reads and processes frames for one connected client.
void handleClient(int fd, ClientRegistry& registry);
