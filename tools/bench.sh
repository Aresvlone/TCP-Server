#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

SERVER_BIN="${SERVER_BIN:-}"
CLIENT_BIN="${CLIENT_BIN:-}"

# Check candidates for tcp_chat_server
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

# Check candidates for load_client
if [ -z "$CLIENT_BIN" ] || [ ! -x "$CLIENT_BIN" ]; then
    CANDIDATES=(
        "$ROOT_DIR/build/load_client"
        "$ROOT_DIR/load_client"
    )
    for c in "${CANDIDATES[@]}"; do
        if [ -x "$c" ]; then
            CLIENT_BIN="$c"
            break
        fi
    done
fi

# Build if missing
if [ -z "$SERVER_BIN" ] || [ ! -x "$SERVER_BIN" ]; then
    echo "[bench] Compiling tcp_chat_server..." >&2
    g++ -std=c++17 -Wall -Wextra -pthread \
        "$ROOT_DIR/src/main.cpp" "$ROOT_DIR/src/server.cpp" \
        "$ROOT_DIR/src/protocol.cpp" "$ROOT_DIR/src/socket_util.cpp" \
        "$ROOT_DIR/src/thread_pool.cpp" \
        -I"$ROOT_DIR/src" -o "$ROOT_DIR/tcp_chat_server"
    SERVER_BIN="$ROOT_DIR/tcp_chat_server"
fi

if [ -z "$CLIENT_BIN" ] || [ ! -x "$CLIENT_BIN" ]; then
    echo "[bench] Compiling load_client..." >&2
    g++ -std=c++17 -Wall -Wextra -pthread \
        "$ROOT_DIR/tools/load_client.cpp" "$ROOT_DIR/src/protocol.cpp" \
        "$ROOT_DIR/src/socket_util.cpp" \
        -I"$ROOT_DIR/src" -o "$ROOT_DIR/load_client"
    CLIENT_BIN="$ROOT_DIR/load_client"
fi

get_free_port() {
    if command -v python3 >/dev/null 2>&1; then
        python3 -c 'import socket; s=socket.socket(); s.bind(("", 0)); print(s.getsockname()[1]); s.close()'
    else
        echo $(( 20000 + RANDOM % 30000 ))
    fi
}

SERVER_PID=""
cleanup() {
    if [ -n "$SERVER_PID" ] && kill -0 "$SERVER_PID" 2>/dev/null; then
        kill -9 "$SERVER_PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

MODES=("v1" "v2 --threads 8" "v2 --threads 32")
CLIENTS=(10 100 500)
M_MSGS=200

ROWS=()

for mode in "${MODES[@]}"; do
    for c in "${CLIENTS[@]}"; do
        echo "[bench] Running benchmark: mode='$mode', clients=$c, msgs=$M_MSGS..." >&2
        PORT=$(get_free_port)
        SERVER_LOG="$(mktemp -t server_bench_XXXXXX.log)"

        SERVER_ARGS=(--port "$PORT")
        if [ "$mode" = "v1" ]; then
            SERVER_ARGS+=(--mode v1)
        elif [ "$mode" = "v2 --threads 8" ]; then
            SERVER_ARGS+=(--mode v2 --threads 8)
        elif [ "$mode" = "v2 --threads 32" ]; then
            SERVER_ARGS+=(--mode v2 --threads 32)
        fi

        "$SERVER_BIN" "${SERVER_ARGS[@]}" > "$SERVER_LOG" 2>&1 &
        SERVER_PID=$!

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
            echo "[bench] ERROR: Server failed to start on port $PORT" >&2
            cat "$SERVER_LOG" >&2
            rm -f "$SERVER_LOG"
            exit 1
        fi

        CLIENT_OUT=$("$CLIENT_BIN" --host 127.0.0.1 --port "$PORT" --clients "$c" --msgs "$M_MSGS" 2>&1 || true)

        kill -TERM "$SERVER_PID" 2>/dev/null || true
        WAITED=0
        while kill -0 "$SERVER_PID" 2>/dev/null; do
            sleep 0.05
            WAITED=$(( WAITED + 1 ))
            if [ "$WAITED" -ge 40 ]; then
                kill -9 "$SERVER_PID" 2>/dev/null || true
                break
            fi
        done
        wait "$SERVER_PID" 2>/dev/null || true
        SERVER_PID=""
        rm -f "$SERVER_LOG"

        FAILED=$(grep -E '^failed:' <<< "$CLIENT_OUT" | awk '{print $2}' || true)
        if [ -z "$FAILED" ]; then
            FAILED=$(grep -E '^connect failures:' <<< "$CLIENT_OUT" | awk '{print $NF}' || true)
        fi
        if [ -z "$FAILED" ]; then
            FAILED=0
        fi

        MSGS_SEC=$(grep -E '^messages/sec:' <<< "$CLIENT_OUT" | awk '{print $2}' || true)
        if [ -z "$MSGS_SEC" ]; then
            MSGS_SEC="0.0000"
        fi

        P95=$(grep -E '^p95 latency:' <<< "$CLIENT_OUT" | awk '{print $3}' || true)
        if [ -z "$P95" ]; then
            P95="0.0000"
        fi

        ROWS+=("| $mode | $c | $FAILED | $MSGS_SEC | $P95 |")
    done
done

echo "| mode | clients | failed | msgs/sec | p95 ms |"
echo "|---|---|---|---|---|"
for row in "${ROWS[@]}"; do
    echo "$row"
done
