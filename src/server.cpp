#include "server.h"

#include "protocol.h"
#include "socket_util.h"

#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {

std::string defaultNick(int fd) {
    return "user" + std::to_string(fd);
}

void sendMessage(const std::shared_ptr<Client>& recipient, std::string message,
                 ClientRegistry& registry) {
    if (message.size() > kMaximumPayloadSize) {
        message.resize(kMaximumPayloadSize);
    }
    const std::string frame = encodeFrame(message);
    if (!recipient->sendFrame(frame)) {
        registry.remove(recipient);
    }
}

void broadcast(int sender_fd, ClientRegistry& registry, std::string message) {
    if (message.size() > kMaximumPayloadSize) {
        message.resize(kMaximumPayloadSize);
    }
    const std::vector<std::shared_ptr<Client>> recipients = registry.snapshotExcept(sender_fd);

    // Do not hold the registry lock while sending: a slow client must not stop
    // other threads from adding, removing, or looking up clients.
    const std::string frame = encodeFrame(message);
    for (const auto& recipient : recipients) {
        if (!recipient->sendFrame(frame)) {
            registry.remove(recipient);
        }
    }
}

bool processMessage(const std::shared_ptr<Client>& client, ClientRegistry& registry,
                    std::string& nick, const std::string& message) {
    if (message == "/quit") {
        return false;
    }
    if (message == "/ping") {
        const std::string frame = encodeFrame("pong");
        if (!client->sendFrame(frame)) {
            return false;
        }
        return true;
    }
    if (message.rfind("/nick ", 0) == 0) {
        const std::string new_nick = message.substr(6);
        if (new_nick.empty() || new_nick.size() > kMaxNickLength) {
            sendMessage(client, "error: invalid nick", registry);
        } else if (registry.setNick(client->fd(), new_nick)) {
            nick = new_nick;
        } else {
            sendMessage(client, "error: nick taken", registry);
        }
        return true;
    }
    if (message.rfind("/msg ", 0) == 0) {
        const std::size_t user_end = message.find(' ', 5);
        if (user_end != std::string::npos && user_end + 1 < message.size()) {
            const std::string user = message.substr(5, user_end - 5);
            const std::string text = message.substr(user_end + 1);
            const auto recipient = registry.findClientByNick(user);
            if (recipient) {
                std::string formatted = nick + ": " + text;
                sendMessage(recipient, std::move(formatted), registry);
            } else {
                sendMessage(client, "error: no such user: " + user, registry);
            }
        }
        return true;
    }

    std::string formatted = nick + ": " + message;
    broadcast(client->fd(), registry, std::move(formatted));
    return true;
}

}  // namespace

Client::Client(int fd, std::string nick)
    : fd_(fd), nick_(std::move(nick)) {}

Client::~Client() {
    closeSocket();
}

int Client::fd() const noexcept {
    return fd_.get();
}

std::string Client::nick() const {
    std::lock_guard<std::mutex> lock(meta_mutex_);
    return nick_;
}

void Client::setNick(const std::string& nick) {
    std::lock_guard<std::mutex> lock(meta_mutex_);
    nick_ = nick;
}

bool Client::sendFrame(const std::string& frame) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (closed_.load()) {
        return false;
    }
    const int s = fd_.get();
    if (s < 0) {
        return false;
    }
    const bool ok = sendAll(s, frame.data(), frame.size());
    if (!ok) {
        closeSocket();
        return false;
    }
    return true;
}

void Client::closeSocket() {
    bool expected = false;
    if (closed_.compare_exchange_strong(expected, true)) {
        const int s = fd_.get();
        if (s >= 0) {
            ::shutdown(s, SHUT_RDWR);
        }
    }
}

bool Client::isClosed() const {
    return closed_.load();
}

ClientRegistry::ClientRegistry(std::size_t max_clients)
    : max_clients_(max_clients) {}

bool ClientRegistry::isNickTakenLocked(const std::string& nick, int exclude_fd) const {
    for (const auto& [fd, client] : clients_) {
        if (fd != exclude_fd && client && client->nick() == nick) {
            return true;
        }
    }
    return false;
}

std::shared_ptr<Client> ClientRegistry::add(int fd) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (clients_.size() >= max_clients_) {
        return nullptr;
    }
    std::string base_nick = defaultNick(fd);
    std::string nick = base_nick;
    int suffix = 1;
    while (isNickTakenLocked(nick, fd)) {
        nick = base_nick + "_" + std::to_string(suffix++);
    }
    auto client = std::make_shared<Client>(fd, std::move(nick));
    clients_[fd] = client;
    return client;
}

void ClientRegistry::remove(int fd) {
    std::shared_ptr<Client> to_close;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = clients_.find(fd);
        if (it != clients_.end()) {
            to_close = it->second;
            clients_.erase(it);
        }
    }
    if (to_close) {
        to_close->closeSocket();
    }
}

void ClientRegistry::remove(const std::shared_ptr<Client>& client) {
    if (client) {
        remove(client->fd());
    }
}

bool ClientRegistry::setNick(int fd, const std::string& nick) {
    if (nick.empty() || nick.size() > kMaxNickLength) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto client = clients_.find(fd);
    if (client == clients_.end()) {
        return false;
    }
    if (isNickTakenLocked(nick, fd)) {
        return false;
    }
    client->second->setNick(nick);
    return true;
}

std::vector<std::shared_ptr<Client>> ClientRegistry::snapshotExcept(int fd) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::shared_ptr<Client>> result;
    result.reserve(clients_.size());
    for (const auto& [client_fd, client] : clients_) {
        if (client_fd != fd && client) {
            result.push_back(client);
        }
    }
    return result;
}

std::shared_ptr<Client> ClientRegistry::findClientByNick(const std::string& nick) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [fd, client] : clients_) {
        (void)fd;
        if (client && client->nick() == nick) {
            return client;
        }
    }
    return nullptr;
}

std::optional<int> ClientRegistry::findFdByNick(const std::string& nick) const {
    auto client = findClientByNick(nick);
    if (client) {
        return client->fd();
    }
    return std::nullopt;
}

std::size_t ClientRegistry::clientCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clients_.size();
}

void ClientRegistry::shutdownAll() {
    std::vector<std::shared_ptr<Client>> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot.reserve(clients_.size());
        for (const auto& [fd, client] : clients_) {
            (void)fd;
            if (client) {
                snapshot.push_back(client);
            }
        }
    }
    for (const auto& client : snapshot) {
        const int fd = client->fd();
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
        }
        client->closeSocket();
    }
}

void handleClient(int fd, ClientRegistry& registry) {
    auto client = registry.add(fd);
    if (!client) {
        ::close(fd);
        return;
    }

    setSocketTimeouts(client->fd(), kDefaultSendTimeoutSeconds, kDefaultRecvTimeoutSeconds);

    std::string nick = client->nick();
    FrameDecoder decoder;
    char buffer[4096];
    bool keep_processing = true;

    while (keep_processing) {
        // TCP is a byte stream, so recv may return fewer bytes than the sender
        // passed to send; FrameDecoder keeps incomplete frames for the next recv.
        const ssize_t received = ::recv(client->fd(), buffer, sizeof(buffer), 0);
        if (received > 0) {
            decoder.feed(buffer, static_cast<std::size_t>(received));
            while (true) {
                const auto message = decoder.next();
                if (!message.has_value()) {
                    break;
                }
                if (!processMessage(client, registry, nick, *message)) {
                    keep_processing = false;
                    break;
                }
            }
            if (decoder.hasError()) {
                keep_processing = false;
            }
            continue;
        }
        if (received == 0) {
            break;
        }
        if (errno != EINTR) {
            break;
        }
    }

    registry.remove(client);
    client->closeSocket();
}
