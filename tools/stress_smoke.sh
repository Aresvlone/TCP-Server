#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

# Resolve or build server and client binaries
SERVER_BIN="${1:-${SERVER_BIN:-}}"
CLIENT_BIN="${2:-${CLIENT_BIN:-}}"

if [ -z "$SERVER_BIN" ] || [ ! -x "$SERVER_BIN" ]; then
    CANDIDATES=(
        "$ROOT_DIR/build/tcp_chat_server"
        "$ROOT_DIR/build/asan/tcp_chat_server"
        "$ROOT_DIR/build/address/tcp_chat_server"
        "$ROOT_DIR/build/tsan/tcp_chat_server"
        "$ROOT_DIR/build/thread/tcp_chat_server"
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
        "$ROOT_DIR/build/asan/simple_client"
        "$ROOT_DIR/build/address/simple_client"
        "$ROOT_DIR/build/tsan/simple_client"
        "$ROOT_DIR/build/thread/simple_client"
        "$ROOT_DIR/simple_client"
    )
    for c in "${CANDIDATES[@]}"; do
        if [ -x "$c" ]; then
            CLIENT_BIN="$c"
            break
        fi
    done
fi

# If binaries still not found, compile them
if [ -z "$SERVER_BIN" ] || [ ! -x "$SERVER_BIN" ] || [ -z "$CLIENT_BIN" ] || [ ! -x "$CLIENT_BIN" ]; then
    BUILD_DIR="$ROOT_DIR/build/stress_tmp"
    mkdir -p "$BUILD_DIR"
    COMPILE_FLAGS=(-std=c++17 -Wall -Wextra -pthread -I"$ROOT_DIR/src")
    if [ "${SANITIZE:-}" = "address" ]; then
        COMPILE_FLAGS+=(-fsanitize=address,undefined)
    elif [ "${SANITIZE:-}" = "thread" ]; then
        COMPILE_FLAGS+=(-fsanitize=thread)
    fi

    echo "[stress_smoke] Building tcp_chat_server and simple_client (${SANITIZE:-none})..."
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

echo "[stress_smoke] Using server: $SERVER_BIN"
echo "[stress_smoke] Using client: $CLIENT_BIN"

# Find a free port
if command -v python3 >/dev/null 2>&1; then
    PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("", 0)); print(s.getsockname()[1]); s.close()')
else
    PORT=$(( 20000 + RANDOM % 30000 ))
fi

SERVER_LOG="$(mktemp -t server_stress_XXXXXX.log)"
CLIENT_PIDS=()
SERVER_PID=""

cleanup() {
    # Terminate any remaining clients
    for pid in "${CLIENT_PIDS[@]:-}"; do
        kill -9 "$pid" 2>/dev/null || true
    done
    # Stop the server
    if [ -n "$SERVER_PID" ] && kill -0 "$SERVER_PID" 2>/dev/null; then
        kill -9 "$SERVER_PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

# Start server
echo "[stress_smoke] Starting server on port $PORT..."
"$SERVER_BIN" --port "$PORT" > "$SERVER_LOG" 2>&1 &
SERVER_PID=$!

# Wait for server to listen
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
    echo "[stress_smoke] ERROR: Server failed to start or bind within timeout."
    cat "$SERVER_LOG"
    exit 1
fi

echo "[stress_smoke] Server is ready. Launching 20 clients (100 messages each)..."
NUM_CLIENTS=20
NUM_MESSAGES=100

for i in $(seq 1 "$NUM_CLIENTS"); do
    "$CLIENT_BIN" --port "$PORT" --count "$NUM_MESSAGES" --delay-ms 10 >/dev/null 2>&1 &
    CLIENT_PIDS+=($!)
done

# Kill clients randomly mid-send
echo "[stress_smoke] Randomly killing clients mid-send..."
sleep 0.15
for _ in $(seq 1 10); do
    sleep 0.05
    IDX=$(( RANDOM % ${#CLIENT_PIDS[@]} ))
    TARGET_PID="${CLIENT_PIDS[$IDX]}"
    if kill -0 "$TARGET_PID" 2>/dev/null; then
        if (( RANDOM % 2 == 0 )); then
            kill -9 "$TARGET_PID" 2>/dev/null || true
        else
            kill -15 "$TARGET_PID" 2>/dev/null || true
        fi
    fi
done

# Wait for remaining clients to complete
for pid in "${CLIENT_PIDS[@]}"; do
    wait "$pid" 2>/dev/null || true
done

echo "[stress_smoke] Clients completed. Stopping server..."
# Gracefully signal server to stop
kill -TERM "$SERVER_PID" 2>/dev/null || true

# Wait for server process to terminate
WAITED=0
while kill -0 "$SERVER_PID" 2>/dev/null; do
    sleep 0.1
    WAITED=$(( WAITED + 1 ))
    if [ "$WAITED" -ge 30 ]; then
        echo "[stress_smoke] Force killing server..."
        kill -9 "$SERVER_PID" 2>/dev/null || true
        break
    fi
done
wait "$SERVER_PID" 2>/dev/null || true

echo "[stress_smoke] Server stopped. Checking for sanitizer reports..."

SANITIZER_FAILED=0
# Check for sanitizer report signatures
if grep -Ei "AddressSanitizer|ThreadSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|runtime error:|ERROR: [A-Z]+Sanitizer|WARNING: ThreadSanitizer|SUMMARY: AddressSanitizer|SUMMARY: ThreadSanitizer" "$SERVER_LOG"; then
    echo "[stress_smoke] FAIL: Sanitizer report detected in server output!"
    SANITIZER_FAILED=1
fi

if grep -Ei "Segmentation fault|core dumped" "$SERVER_LOG"; then
    echo "[stress_smoke] FAIL: Server crash detected!"
    SANITIZER_FAILED=1
fi

if [ "$SANITIZER_FAILED" -ne 0 ]; then
    echo "=== Server Output Log ==="
    cat "$SERVER_LOG"
    echo "========================="
    exit 1
fi

echo "[stress_smoke] SUCCESS: No sanitizer reports or errors detected."
rm -f "$SERVER_LOG"
exit 0
