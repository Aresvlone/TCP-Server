#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

SERVER_BIN="${1:-${SERVER_BIN:-}}"
CLIENT_BIN="${2:-${CLIENT_BIN:-}}"

if [ -z "$SERVER_BIN" ] || [ ! -x "$SERVER_BIN" ]; then
    CANDIDATES=(
        "$ROOT_DIR/build/tcp_chat_server"
        "$ROOT_DIR/tcp_chat_server"
    )
    for c in "${CANDIDATES[@]}"; do
        if [ -x "$c" ]; then
            SERVER_BIN="$c"
            break
        fi
    done
fi

if [ -z "$CLIENT_BIN" ] || [ ! -x "$CLIENT_BIN" ]; then
    CANDIDATES=(
        "$ROOT_DIR/build/simple_client"
        "$ROOT_DIR/simple_client"
    )
    for c in "${CANDIDATES[@]}"; do
        if [ -x "$c" ]; then
            CLIENT_BIN="$c"
            break
        fi
    done
fi

if [ -z "$SERVER_BIN" ] || [ ! -x "$SERVER_BIN" ] || [ -z "$CLIENT_BIN" ] || [ ! -x "$CLIENT_BIN" ]; then
    BUILD_DIR="$ROOT_DIR/build/demo_tmp"
    mkdir -p "$BUILD_DIR"
    COMPILE_FLAGS=(-std=c++17 -Wall -Wextra -pthread -I"$ROOT_DIR/src")

    g++ "${COMPILE_FLAGS[@]}" "$ROOT_DIR/src/main.cpp" "$ROOT_DIR/src/protocol.cpp" \
        "$ROOT_DIR/src/server.cpp" "$ROOT_DIR/src/socket_util.cpp" \
        "$ROOT_DIR/src/thread_pool.cpp" \
        -o "$BUILD_DIR/tcp_chat_server"
    g++ "${COMPILE_FLAGS[@]}" "$ROOT_DIR/tools/simple_client.cpp" "$ROOT_DIR/src/protocol.cpp" \
        "$ROOT_DIR/src/socket_util.cpp" \
        -o "$BUILD_DIR/simple_client"

    SERVER_BIN="$BUILD_DIR/tcp_chat_server"
    CLIENT_BIN="$BUILD_DIR/simple_client"
fi

if command -v python3 >/dev/null 2>&1; then
    PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("", 0)); print(s.getsockname()[1]); s.close()')
else
    PORT=$(( 20000 + RANDOM % 30000 ))
fi

SERVER_LOG="$(mktemp -t server_demo_XXXXXX.log)"
CLIENT1_LOG="$(mktemp -t client1_demo_XXXXXX.log)"
CLIENT2_LOG="$(mktemp -t client2_demo_XXXXXX.log)"
CLIENT3_LOG="$(mktemp -t client3_demo_XXXXXX.log)"

CLIENT_PIDS=()
SERVER_PID=""

cleanup() {
    for pid in "${CLIENT_PIDS[@]:-}"; do
        kill -9 "$pid" 2>/dev/null || true
    done
    if [ -n "$SERVER_PID" ] && kill -0 "$SERVER_PID" 2>/dev/null; then
        kill -9 "$SERVER_PID" 2>/dev/null || true
    fi
    rm -f "$SERVER_LOG" "$CLIENT1_LOG" "$CLIENT2_LOG" "$CLIENT3_LOG"
}
trap cleanup EXIT INT TERM

# Start server in mode v2 with --threads 2
"$SERVER_BIN" --mode v2 --threads 2 --port "$PORT" > "$SERVER_LOG" 2>&1 &
SERVER_PID=$!

# Wait for server to be ready
READY=0
for _ in $(seq 1 50); do
    if command -v python3 >/dev/null 2>&1; then
        if python3 -c "import socket; s=socket.socket(); s.connect(('127.0.0.1', $PORT)); s.close()" 2>/dev/null; then
            READY=1
            break
        fi
    elif (echo > /dev/tcp/127.0.0.1/"$PORT") 2>/dev/null; then
        READY=1
        break
    fi
    sleep 0.05
done

if [ "$READY" -ne 1 ]; then
    echo "ERROR: Server failed to start."
    exit 1
fi

# Connect client 1 (occupies worker 1)
"$CLIENT_BIN" --port "$PORT" --count 0 --hold-sec 5 --print-received > "$CLIENT1_LOG" 2>&1 &
CLIENT_PIDS+=($!)
sleep 0.2

# Connect client 2 (occupies worker 2)
"$CLIENT_BIN" --port "$PORT" --count 0 --hold-sec 5 --print-received > "$CLIENT2_LOG" 2>&1 &
CLIENT_PIDS+=($!)
sleep 0.2

# Connect client 3 and send message (will be queued in thread pool)
TEST_MSG="Message from client 3"
"$CLIENT_BIN" --port "$PORT" --message "$TEST_MSG" --hold-sec 3 > "$CLIENT3_LOG" 2>&1 &
CLIENT_PIDS+=($!)

# Wait 2 seconds and check if any other client received it
sleep 2

RECEIVED="NO"
if grep -F "$TEST_MSG" "$CLIENT1_LOG" >/dev/null 2>&1 || grep -F "$TEST_MSG" "$CLIENT2_LOG" >/dev/null 2>&1; then
    RECEIVED="YES"
fi

echo "Did any other client receive the message within 2 seconds? $RECEIVED"
echo "Expected result: NO"
echo "each worker is blocked in recv for the lifetime of one client, so pool size caps concurrent clients."

if [ "$RECEIVED" = "NO" ]; then
    exit 0
else
    exit 1
fi
