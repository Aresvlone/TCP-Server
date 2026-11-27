#include <atomic>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <vector>

#include "server.h"
#include "socket_util.h"
#include "thread_pool.h"

namespace {

struct Options {
    int port = 8080;
    std::string mode = "v1";
    int threads = 1;
    bool threads_specified = false;
};

bool parse_positive_number(std::string_view text, int& value) {
    const char* first = text.data();
    const char* last = first + text.size();
    const auto result = std::from_chars(first, last, value);

    // A flag is valid only when every character was part of one positive number.
    return result.ec == std::errc{} && result.ptr == last && value > 0;
}

bool parse_options(int argc, char* argv[], Options& options) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view flag = argv[index];

        // Each supported flag needs one value after it.
        if (index + 1 >= argc) {
            return false;
        }

        const std::string_view value = argv[++index];
        if (flag == "--port") {
            if (!parse_positive_number(value, options.port) || options.port > 65535) {
                return false;
            }
        } else if (flag == "--mode") {
            if (value != "v1" && value != "v2") {
                return false;
            }
            options.mode = value;
        } else if (flag == "--threads") {
            if (!parse_positive_number(value, options.threads)) {
                return false;
            }
            options.threads_specified = true;
        } else {
            return false;
        }
    }
    return true;
}

void print_usage(const char* program) {
    std::cerr << "Usage: " << program
              << " [--port 1-65535] [--mode v1|v2] [--threads N]\n";
}

static std::atomic<bool> running{true};

void handle_signal(int) {
    running.store(false);
}

void runV1Server(int port) {
    Fd listen_fd(makeListenSocket(port));
    if (listen_fd.get() < 0) {
        std::cerr << "Could not create the listening socket.\n";
        return;
    }

    running.store(true);
    struct sigaction sa{};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    ClientRegistry registry;
    std::vector<std::thread> client_threads;

    // Mutex-protected list of thread IDs that have completed handling their clients.
    std::mutex finished_mutex;
    std::vector<std::thread::id> finished_ids;

    // Helper to join finished client threads and remove them from client_threads.
    auto reap_finished_threads = [&]() {
        std::vector<std::thread::id> to_reap;
        {
            // Lock the mutex and swap out the list of finished thread IDs.
            std::lock_guard<std::mutex> lock(finished_mutex);
            to_reap.swap(finished_ids);
        }
        // Join each finished thread by matching its thread id and erase it.
        for (const auto& id : to_reap) {
            for (auto it = client_threads.begin(); it != client_threads.end(); ++it) {
                if (it->get_id() == id) {
                    if (it->joinable()) {
                        it->join();
                    }
                    client_threads.erase(it);
                    break;
                }
            }
        }
    };

    std::cout << "Listening for clients...\n";
    while (running.load()) {
        // Reap finished client threads before each accept call.
        reap_finished_threads();

        const int client_fd = ::accept(listen_fd.get(), nullptr, nullptr);
        if (client_fd < 0) {
            const int accept_errno = errno;
            // Check if server is shutting down.
            if (!running.load()) {
                break;
            }
            // EINTR: interrupted by a signal, continue the loop.
            if (accept_errno == EINTR) {
                continue;
            }
            // EMFILE/ENFILE/ENOBUFS/ENOMEM: transient resource exhaustion; sleep 100ms and retry.
            if (accept_errno == EMFILE || accept_errno == ENFILE || accept_errno == ENOBUFS ||
                accept_errno == ENOMEM) {
                std::cerr << "accept: transient resource exhaustion: "
                          << std::strerror(accept_errno) << '\n';
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            // Other fatal socket errors: break out of accept loop to the shutdown path.
            std::cerr << "accept failed: " << std::strerror(accept_errno) << '\n';
            break;
        }

        // Spawn a client thread; upon completion, it records its thread ID in the finished list.
        client_threads.emplace_back([client_fd, &registry, &finished_mutex, &finished_ids]() {
            handleClient(client_fd, registry);
            const auto my_id = std::this_thread::get_id();
            std::lock_guard<std::mutex> lock(finished_mutex);
            finished_ids.push_back(my_id);
        });
    }

    // ALWAYS run the normal shutdown path:
    // 1. Close the listen socket.
    listen_fd.reset();

    // 2. Call shutdown(fd, SHUT_RDWR) on every client fd to unblock any pending recv calls.
    registry.shutdownAll();

    // 3. Reap handlers that finished while shutdown was closing their sockets.
    reap_finished_threads();

    // 4. Join all remaining client threads (shutdown must still join the rest).
    for (std::thread& t : client_threads) {
        if (t.joinable()) {
            t.join();
        }
    }
}

void runV2Server(int port, int threads) {
    Fd listen_fd(makeListenSocket(port));
    if (listen_fd.get() < 0) {
        std::cerr << "Could not create the listening socket.\n";
        return;
    }

    running.store(true);
    struct sigaction sa{};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    ClientRegistry registry;
    auto pool = std::make_unique<ThreadPool>(static_cast<std::size_t>(threads));
    std::cout << "Listening for clients...\n";
    while (running.load()) {
        const int client_fd = ::accept(listen_fd.get(), nullptr, nullptr);
        if (client_fd < 0) {
            const int accept_errno = errno;
            // Check if server is shutting down.
            if (!running.load()) {
                break;
            }
            // EINTR: interrupted by a signal, continue the loop.
            if (accept_errno == EINTR) {
                continue;
            }
            // EMFILE/ENFILE/ENOBUFS/ENOMEM: transient resource exhaustion; sleep 100ms and retry.
            if (accept_errno == EMFILE || accept_errno == ENFILE || accept_errno == ENOBUFS ||
                accept_errno == ENOMEM) {
                std::cerr << "accept: transient resource exhaustion: "
                          << std::strerror(accept_errno) << '\n';
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            // Other fatal socket errors: break out of accept loop to the shutdown path.
            std::cerr << "accept failed: " << std::strerror(accept_errno) << '\n';
            break;
        }

        std::cout << "v2: queued client fd=" << client_fd << '\n';
        auto client_holder = std::make_shared<Fd>(client_fd);
        pool->submit([client_holder, client_fd, &registry]() {
            std::cout << "v2: client fd=" << client_fd << " started\n";
            const int fd = client_holder->release();
            if (fd >= 0) {
                handleClient(fd, registry);
            }
        });
    }

    // ALWAYS run the normal shutdown path:
    // 1. Close the listen socket.
    listen_fd.reset();

    // 2. Call shutdown(fd, SHUT_RDWR) on every client fd to unblock any pending recv calls.
    registry.shutdownAll();

    // 3. Destroy the thread pool (stops accepting, joins all worker threads).
    pool.reset();
}

}  // namespace

int main(int argc, char* argv[]) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        print_usage(argv[0]);
        return 1;
    }

    if (options.mode == "v2" && !options.threads_specified) {
        options.threads = 8;
    }

    std::cout << "port=" << options.port << '\n'
              << "mode=" << options.mode << '\n'
              << "threads=" << options.threads << '\n';

    if (options.mode == "v1") {
        runV1Server(options.port);
    } else if (options.mode == "v2") {
        runV2Server(options.port, options.threads);
    } else {
        std::cerr << "Unknown mode: " << options.mode << '\n';
        return 1;
    }

    return 0;
}
