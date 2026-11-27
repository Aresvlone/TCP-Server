#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <unistd.h>

#include "protocol.h"
#include "socket_util.h"

namespace {

struct Config {
    std::string host = "127.0.0.1";
    int port = 8080;
    int clients = 10;
    int msgs = 100;
};

bool parse_positive_int(std::string_view str, int& val) {
    try {
        size_t pos = 0;
        int parsed = std::stoi(std::string(str), &pos);
        if (pos == str.size() && parsed > 0) {
            val = parsed;
            return true;
        }
    } catch (...) {}
    return false;
}

bool parse_args(int argc, char* argv[], Config& config) {
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--host" && i + 1 < argc) {
            config.host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            if (!parse_positive_int(argv[++i], config.port) || config.port > 65535) {
                return false;
            }
        } else if (arg == "--clients" && i + 1 < argc) {
            if (!parse_positive_int(argv[++i], config.clients)) {
                return false;
            }
        } else if (arg == "--msgs" && i + 1 < argc) {
            if (!parse_positive_int(argv[++i], config.msgs)) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

double get_percentile(const std::vector<double>& sorted_vals, double p) {
    if (sorted_vals.empty()) {
        return 0.0;
    }
    const std::size_t idx = static_cast<std::size_t>(
        std::min(static_cast<double>(sorted_vals.size() - 1),
                 std::floor(p * static_cast<double>(sorted_vals.size())))
    );
    return sorted_vals[idx];
}

}  // namespace

int main(int argc, char* argv[]) {
    Config config;
    if (!parse_args(argc, argv, config)) {
        std::cerr << "Usage: " << argv[0]
                  << " [--host <ip>] [--port <port>] [--clients <N>] [--msgs <M>]\n";
        return 1;
    }

    std::atomic<int> connect_failures{0};
    std::atomic<int> failed_clients{0};
    std::mutex latencies_mutex;
    std::vector<double> latencies_ms;
    latencies_ms.reserve(static_cast<std::size_t>(config.clients) * config.msgs);

    const std::string ping_frame = encodeFrame("/ping");

    const auto overall_start = std::chrono::steady_clock::now();

    std::vector<std::thread> client_threads;
    client_threads.reserve(config.clients);

    for (int c = 0; c < config.clients; ++c) {
        client_threads.emplace_back([&]() {
            Fd sock(::socket(AF_INET, SOCK_STREAM, 0));
            if (sock.get() < 0) {
                connect_failures.fetch_add(1, std::memory_order_relaxed);
                failed_clients.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(static_cast<std::uint16_t>(config.port));
            if (::inet_pton(AF_INET, config.host.c_str(), &addr.sin_addr) <= 0) {
                connect_failures.fetch_add(1, std::memory_order_relaxed);
                failed_clients.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            if (::connect(sock.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
                connect_failures.fetch_add(1, std::memory_order_relaxed);
                failed_clients.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            std::vector<double> thread_latencies;
            thread_latencies.reserve(config.msgs);

            FrameDecoder decoder;
            char buffer[4096];

            for (int m = 0; m < config.msgs; ++m) {
                const auto t0 = std::chrono::steady_clock::now();

                if (!sendAll(sock.get(), ping_frame.data(), ping_frame.size())) {
                    break;
                }

                bool received_pong = false;
                while (!received_pong) {
                    while (auto msg = decoder.next()) {
                        if (*msg == "pong") {
                            received_pong = true;
                            break;
                        }
                    }
                    if (received_pong || decoder.hasError()) {
                        break;
                    }

                    const ssize_t received = ::recv(sock.get(), buffer, sizeof(buffer), 0);
                    if (received < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        break;
                    }
                    if (received == 0) {
                        break;
                    }
                    decoder.feed(buffer, static_cast<std::size_t>(received));
                }

                if (!received_pong) {
                    break;
                }

                const auto t1 = std::chrono::steady_clock::now();
                const double rtt_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
                thread_latencies.push_back(rtt_ms);
            }

            if (thread_latencies.size() < static_cast<std::size_t>(config.msgs)) {
                failed_clients.fetch_add(1, std::memory_order_relaxed);
            }

            if (!thread_latencies.empty()) {
                std::lock_guard<std::mutex> lock(latencies_mutex);
                latencies_ms.insert(latencies_ms.end(), thread_latencies.begin(), thread_latencies.end());
            }
        });
    }

    for (auto& t : client_threads) {
        if (t.joinable()) {
            t.join();
        }
    }

    const auto overall_end = std::chrono::steady_clock::now();
    const double elapsed_seconds = std::chrono::duration<double>(overall_end - overall_start).count();

    const std::size_t total_messages = latencies_ms.size();
    const double msgs_per_sec = (elapsed_seconds > 0.0) ? (static_cast<double>(total_messages) / elapsed_seconds) : 0.0;

    std::sort(latencies_ms.begin(), latencies_ms.end());

    const double p50 = get_percentile(latencies_ms, 0.50);
    const double p95 = get_percentile(latencies_ms, 0.95);
    const double p99 = get_percentile(latencies_ms, 0.99);

    std::cout << std::fixed << std::setprecision(4);
    std::cout << "total messages: " << total_messages << '\n'
              << "elapsed seconds: " << elapsed_seconds << '\n'
              << "messages/sec: " << msgs_per_sec << '\n'
              << "p50 latency: " << p50 << " ms\n"
              << "p95 latency: " << p95 << " ms\n"
              << "p99 latency: " << p99 << " ms\n";

    const int failed = failed_clients.load(std::memory_order_relaxed);
    std::cout << "failed: " << failed << '\n';
    const int conn_failed = connect_failures.load(std::memory_order_relaxed);
    if (conn_failed > 0) {
        std::cout << "connect failures: " << conn_failed << '\n';
    }

    return 0;
}
