# TCP Chat Server

A high-performance, multithreaded TCP chat server and framing protocol implemented in C++17.
It features thread-safe client management, length-prefixed protocol decoding, graceful shutdown, and dual execution modes (thread-per-client and thread-pool).

---

## Architecture

The server consists of a non-blocking-ready accept loop, a thread-safe client registry, dedicated client handling routines, and an optional bounded thread pool.

```
                      +-----------------------------+
                      |     Listening Socket        |
                      |  (SO_REUSEADDR, SOMAXCONN)  |
                      +--------------+--------------+
                                     |
                                     v
                      +-----------------------------+
                      |   Accept Loop (Main Thread) |
                      |    (handles SIGINT/SIGTERM) |
                      +--------------+--------------+
                                     |
                +--------------------+--------------------+
                |                                         |
     Mode v1: Thread-per-Client                   Mode v2: ThreadPool
                |                                         |
                v                                         v
        +---------------+                     +-----------------------+
        |  std::thread  |                     |   ThreadPool Queue    |
        +-------+-------+                     +-----------+-----------+
                |                                         |
                |                                         v
                |                             +-----------------------+
                |                             | Worker Threads (1..N) |
                |                             +-----------+-----------+
                |                                         |
                +--------------------+--------------------+
                                     |
                                     v
                      +-----------------------------+
                      |      handleClient(fd)       |
                      |  - SO_RCVTIMEO / SNDTIMEO   |
                      |  - FrameDecoder buffer      |
                      |  - Command routing          |
                      +--------------+--------------+
                                     |
                                     v
                      +-----------------------------+
                      |       ClientRegistry        |
                      |  - std::map<fd, shared_ptr> |
                      |  - Nickname mapping & lookup|
                      |  - Snapshot-based broadcast |
                      +--------------+--------------+
                                     |
                                     v
                      +-----------------------------+
                      |      Client Connection      |
                      |  - Per-client send_mutex_   |
                      |  - RAII Fd socket wrapper   |
                      |  - Atomic closed_ flag      |
                      +-----------------------------+
```

### Key Components

- **Accept Loop (`src/main.cpp`)**: Runs on the main thread, monitors an atomic `running` flag, and accepts incoming TCP connections. In `v1`, it launches a dedicated `std::thread` per connection; in `v2`, it enqueues client tasks into a `ThreadPool`.
- **ThreadPool (`src/thread_pool.{h,cpp}`)**: Maintains a thread-safe job queue synchronized via `std::mutex` and `std::condition_variable` with spurious-wakeup protection.
- **Client Handler (`handleClient` in `src/server.cpp`)**: Feeds inbound bytes into `FrameDecoder`, enforces socket receive and send timeouts (`SO_RCVTIMEO`/`SO_SNDTIMEO`), and processes wire commands.
- **Client Registry (`ClientRegistry` in `src/server.{h,cpp}`)**: Manages active `Client` instances inside a `std::map<int, std::shared_ptr<Client>>`. Protects registrations with a mutex, guarantees unique nicknames, provides thread-safe snapshots for broadcasting without holding locks during I/O, and supports bulk socket shutdown.
- **Client Class (`Client` in `src/server.{h,cpp}`)**: Encapsulates an open socket file descriptor (`Fd`), an atomic `closed_` state flag, and a per-connection `send_mutex_` to serialize outbound frames and prevent byte-stream interleaving across multiple sender threads.

---

## Protocol Specification

Communication is conducted over raw TCP using length-prefixed frames.

### Binary Framing Format

Every wire frame begins with a fixed 4-byte header followed by the frame payload:

```
+---------------------------+-----------------------------------------------+
| Payload Length (4 bytes)  |             Payload (N bytes)                 |
| uint32_t (big-endian)     |             UTF-8 string                      |
+---------------------------+-----------------------------------------------+
```

- **Length Header**: 32-bit unsigned integer in network byte order (big-endian).
- **Payload**: String payload up to `MAX_FRAME_SIZE` bytes. Frames exceeding this length are rejected by the decoder; `encodeFrame` clamps outgoing payloads.
- **FrameDecoder**: Reassembles fragmented TCP chunks across multiple `recv()` calls and handles split headers cleanly.

### Wire Commands & Routing

Incoming messages decoded from the payload are interpreted as follows:

| Command | Behavior |
|---|---|
| `/ping` | Replies directly to the sender with a length-prefixed `"pong"` frame. Does not broadcast. |
| `/nick <new_nick>` | Requests a nickname update (up to 32 characters). Nicknames must be unique across all active clients; duplicates are rejected. |
| `/msg <nick> <text>` | Sends a private direct message formatted as `<sender_nick>: <text>` exclusively to the recipient identified by `<nick>`. |
| `/quit` | Gracefully closes the sender connection. |
| `<message>` | Any standard message is formatted as `<sender_nick>: <message>` and broadcast to all other connected clients. |

---

## Building, Running, and Testing

### Prerequisites

- C++17 compliant compiler (`g++` 8+ or `clang++` 7+)
- `pthread` support
- CMake 3.16+ (optional, direct `g++` compilation supported)

### How to Build

#### Using CMake

```bash
cmake -B build
cmake --build build
```

#### Using CMake Presets

```bash
# Standard build without sanitizers
cmake --preset default
cmake --build --preset default
```

#### Direct Compilation (`g++`)

```bash
# Server binary
g++ -std=c++17 -Wall -Wextra -pthread \
    src/main.cpp src/server.cpp src/protocol.cpp src/socket_util.cpp src/thread_pool.cpp \
    -Isrc -o tcp_chat_server

# Simple test client
g++ -std=c++17 -Wall -Wextra -pthread \
    tools/simple_client.cpp src/protocol.cpp src/socket_util.cpp \
    -Isrc -o simple_client

# Benchmark load client
g++ -std=c++17 -Wall -Wextra -pthread \
    tools/load_client.cpp src/protocol.cpp src/socket_util.cpp \
    -Isrc -o load_client
```

---

### How to Run

Start the server:
```bash
./tcp_chat_server --port 8080 --mode v1
```

Supported server command-line flags:
- `--port <1-65535>`: Port to listen on (default: `8080`).
- `--mode <v1|v2>`: Server concurrency mode:
  - `v1`: Thread-per-client (default).
  - `v2`: Fixed-size worker thread pool.
- `--threads <N>`: Worker thread pool count in `v2` mode (default: `8`).

---

### How to Test

#### Unit & Integration Tests

Run the test suite via CTest:
```bash
ctest --test-dir build --output-on-failure
```

Or compile and execute the standalone test suite directly:
```bash
g++ -std=c++17 -Wall -Wextra -pthread \
    tests/all_tests.cpp src/protocol.cpp src/server.cpp src/socket_util.cpp src/thread_pool.cpp \
    -Isrc -o test_runner
./test_runner
```

#### Stress & Sanitizer Smoke Test

A stress testing script is located at [`tools/stress_smoke.sh`](tools/stress_smoke.sh). It spawns 20 concurrent clients, transmits 100 messages each, terminates clients randomly mid-send with `SIGKILL`/`SIGTERM`, and asserts clean shutdown without memory leaks or crashes:

```bash
./tools/stress_smoke.sh
```

---

## v1 vs v2 Design and Pool-Size Limitation

The server provides two concurrency architectures to contrast thread models:

### Mode v1: Thread-per-Client

- **Design**: For each accepted TCP connection, the main thread creates a dedicated `std::thread` executing `handleClient`. The thread handle is tracked in a thread registry and cleanly joined on shutdown.
- **Advantage**: Every connected client is serviced immediately and independently without queuing.
- **Limitation**: System resource exhaustion under high connection counts. Each thread consumes OS stack memory and kernel thread table entries.

### Mode v2: ThreadPool

- **Design**: The server initializes a fixed `ThreadPool` of `--threads N` (default: 8) worker threads. When a client connects, its socket file descriptor is submitted to the pool queue.
- **The Pool-Size Limitation**:
  `handleClient` runs a synchronous loop blocking on `::recv()` for the full duration of a client connection. Because worker threads remain blocked inside `recv()` until the connected client disconnects or times out, **each worker thread is monopolized by a single connection**.
  
  Therefore, the thread pool size strictly caps the number of concurrent connections that can be actively serviced at one time. If a pool has 8 workers and 8 clients stay connected, any 9th client connection will be accepted and queued, but will receive **no service** until one of the active 8 clients closes its connection.

This limitation is demonstrated via the included reproduction script [`tools/pool_limit_demo.sh`](tools/pool_limit_demo.sh):
```bash
./tools/pool_limit_demo.sh
```
Expected output:
```text
Did any other client receive the message within 2 seconds? NO
Expected result: NO
each worker is blocked in recv for the lifetime of one client, so pool size caps concurrent clients.
```

---

## Benchmark Results

Benchmarks were gathered using [`tools/load_client.cpp`](tools/load_client.cpp) across concurrency levels (10, 100, 500 client threads) sending 200 `/ping` messages each sequentially via [`tools/bench.sh`](tools/bench.sh). Round-trip times were measured using `std::chrono::steady_clock`.

To run the automated benchmark matrix:
```bash
./tools/bench.sh
```

### Benchmark Summary Table

| mode | clients | failed | msgs/sec | p95 ms |
|---|---|---|---|---|
| v1 | 10 | 0 | 379641.2808 | 0.0270 |
| v1 | 100 | 0 | 479323.4599 | 0.2759 |
| v1 | 500 | 0 | 572512.9305 | 1.5355 |
| v2 --threads 8 | 10 | 0 | 431273.0772 | 0.0286 |
| v2 --threads 8 | 100 | 0 | 680143.2055 | 0.0246 |
| v2 --threads 8 | 500 | 0 | 676163.1162 | 0.0241 |
| v2 --threads 32 | 10 | 0 | 421335.9467 | 0.0286 |
| v2 --threads 32 | 100 | 0 | 652326.9759 | 0.1572 |
| v2 --threads 32 | 500 | 0 | 649739.6324 | 0.1695 |

---

## Sanitizer Usage

The codebase is built and tested cleanly under both AddressSanitizer (ASan) and ThreadSanitizer (TSan).

> [!NOTE]
> AddressSanitizer and ThreadSanitizer are mutually exclusive; select either `address` or `thread`.

### Building with CMake

```bash
# AddressSanitizer (detects leaks, use-after-free, buffer overflows)
cmake -B build -DSANITIZE=address
cmake --build build

# ThreadSanitizer (detects data races and thread synchronization defects)
cmake -B build -DSANITIZE=thread
cmake --build build
```

Using CMake presets:
```bash
cmake --preset asan && cmake --build --preset asan
cmake --preset tsan && cmake --build --preset tsan
```

### Running Stress Tests with Sanitizers

```bash
SANITIZE=address ./tools/stress_smoke.sh
```

### Graceful Signal Shutdown under ASan

The server registers handlers for `SIGINT` and `SIGTERM`. Upon receiving a signal:
1. The listening socket is immediately closed to stop accepting new connections.
2. `::shutdown(fd, SHUT_RDWR)` is invoked across all active client sockets in `ClientRegistry`, unblocking any threads blocked in `recv()`.
3. In `v1`, all active worker threads are joined; in `v2`, the `ThreadPool` stops accepting jobs and joins all worker threads.
4. All dynamic memory and file descriptors are reclaimed, producing a clean exit code `0` with zero memory leaks under LeakSanitizer/AddressSanitizer.

---

## Future Work

- **`epoll` Non-Blocking Reactor Loop**: Transition from synchronous blocking I/O (`recv()`) to an asynchronous edge- or level-triggered `epoll` event loop.
- **Reactor + Worker Pool**: Separate network event notification from request execution. An event loop thread monitors read and write readiness (`EPOLLIN` / `EPOLLOUT`) across thousands of concurrent connections and dispatches completed frame buffers to a worker thread pool, resolving the connection-capacity ceiling of blocking thread pools.
