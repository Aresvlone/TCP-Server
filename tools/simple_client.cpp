#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include "protocol.h"
#include "socket_util.h"

int main(int argc, char* argv[]) {
    int port = 8080;
    std::string host = "127.0.0.1";
    int count = 100;
    int delay_ms = 5;
    std::string nick = "";
    int hold_sec = 0;
    std::string message = "";
    bool print_received = false;
    bool interactive = false;
    bool message_specified = false;
    bool count_specified = false;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            port = std::stoi(argv[++i]);
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--count" && i + 1 < argc) {
            count = std::stoi(argv[++i]);
            count_specified = true;
        } else if (arg == "--delay-ms" && i + 1 < argc) {
            delay_ms = std::stoi(argv[++i]);
        } else if (arg == "--nick" && i + 1 < argc) {
            nick = argv[++i];
        } else if (arg == "--hold-sec" && i + 1 < argc) {
            hold_sec = std::stoi(argv[++i]);
        } else if (arg == "--message" && i + 1 < argc) {
            message = argv[++i];
            message_specified = true;
        } else if (arg == "--print-received") {
            print_received = true;
        } else if (arg == "--interactive") {
            interactive = true;
        }
    }

    if (interactive && (message_specified || count_specified)) {
        std::cerr << "--interactive cannot be combined with --message or --count\n";
        return 2;
    }
    if (interactive) {
        print_received = true;
    }

    Fd sock(::socket(AF_INET, SOCK_STREAM, 0));
    if (sock.get() < 0) {
        std::cerr << "Failed to create socket\n";
        return 1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) <= 0) {
        std::cerr << "Invalid address\n";
        return 1;
    }

    // Connect with retries in case the server is still binding
    bool connected = false;
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (::connect(sock.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            connected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!connected) {
        std::cerr << "Failed to connect to " << host << ":" << port << "\n";
        return 1;
    }

    auto done = std::make_shared<std::atomic<bool>>(false);
    auto local_shutdown = std::make_shared<std::atomic<bool>>(false);

    // Drain incoming broadcast frames asynchronously so client receive buffer doesn't stall
    std::thread reader([fd = sock.get(), print_received, interactive, done, local_shutdown]() {
        char buf[4096];
        FrameDecoder decoder;
        while (true) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) {
                done->store(true);
                if (interactive && !local_shutdown->load()) {
                    std::cerr << "disconnected\n";
                }
                break;
            }
            if (print_received) {
                decoder.feed(buf, static_cast<std::size_t>(n));
                while (auto payload = decoder.next()) {
                    std::cout << *payload << std::endl;
                }
            }
        }
    });

    if (!nick.empty()) {
        std::string nick_frame = encodeFrame("/nick " + nick);
        if (!sendAll(sock.get(), nick_frame.data(), nick_frame.size())) {
            if (interactive) {
                std::cerr << "send failed\n";
                local_shutdown->store(true);
                ::shutdown(sock.get(), SHUT_RDWR);
                reader.join();
                return 1;
            }
            reader.detach();
            return 1;
        }
    }

    if (interactive) {
        int exit_code = 0;
        bool prompt_shown = false;
        bool input_eof = false;
        while (!done->load()) {
            if (::isatty(STDIN_FILENO) && !prompt_shown) {
                std::cout << "> " << std::flush;
                prompt_shown = true;
            }

            pollfd input{};
            input.fd = STDIN_FILENO;
            input.events = POLLIN | POLLHUP | POLLERR;
            const int poll_result = ::poll(&input, 1, 200);
            if (poll_result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                exit_code = 1;
                break;
            }
            if (done->load()) {
                break;
            }
            if (poll_result == 0 || (input.revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }

            std::string line;
            if (!std::getline(std::cin, line)) {
                input_eof = true;
                break;
            }
            prompt_shown = false;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }

            try {
                if (line.size() > kMaximumPayloadSize) {
                    std::cerr << "warning: line exceeds maximum frame size; skipped\n";
                    continue;
                }
                const std::string frame = encodeFrame(line);
                if (!sendAll(sock.get(), frame.data(), frame.size())) {
                    std::cerr << "send failed\n";
                    exit_code = 1;
                    break;
                }
            } catch (...) {
                std::cerr << "warning: could not encode line; skipped\n";
            }
        }

        if (input_eof) {
            for (int attempt = 0; attempt < 2 && !done->load(); ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        local_shutdown->store(true);
        ::shutdown(sock.get(), SHUT_RDWR);
        reader.join();
        return exit_code;
    }

    reader.detach();

    const pid_t pid = ::getpid();
    if (!message.empty()) {
        std::string frame = encodeFrame(message);
        sendAll(sock.get(), frame.data(), frame.size());
    } else {
        for (int i = 0; i < count; ++i) {
            std::string msg = "client_" + std::to_string(pid) + " msg " + std::to_string(i);
            std::string frame = encodeFrame(msg);
            if (!sendAll(sock.get(), frame.data(), frame.size())) {
                break;
            }
            if (delay_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
            }
        }
    }

    if (hold_sec > 0) {
        std::this_thread::sleep_for(std::chrono::seconds(hold_sec));
    }

    return 0;
}
