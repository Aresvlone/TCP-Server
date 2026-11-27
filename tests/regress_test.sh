#!/usr/bin/env bash
set -u

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
SERVER="$BUILD_DIR/tcp_chat_server"
CLIENT="$BUILD_DIR/simple_client"
TMP_DIR="$(mktemp -d -t tcp_chat_regress.XXXXXX)"
PIDS=()

cleanup() {
    local pid
    for pid in "${PIDS[@]:-}"; do
        kill -KILL "$pid" 2>/dev/null || true
    done
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT INT TERM

check_line() {
    grep -Fx -- "$1" "$2" >/dev/null 2>&1
}

start_server() {
    local mode="$1" port="$2" log="$3"
    "$SERVER" --port "$port" --mode "$mode" ${4:-} >"$log" 2>&1 &
    PIDS+=("$!")
    timeout 2s sleep 0.5
}

stop_server() {
    local pid="$1"
    kill -INT "$pid" 2>/dev/null || true
    for _ in $(seq 1 20); do
        if ! kill -0 "$pid" 2>/dev/null; then
            return 0
        fi
        timeout 2s sleep 0.1
    done
    kill -KILL "$pid" 2>/dev/null || true
    return 1
}

run_command_checks() {
    local mode="$1" port="$2"
    local dir="$TMP_DIR/$mode"
    mkdir -p "$dir"
    start_server "$mode" "$port" "$dir/server.log"
    local server_pid="${PIDS[$((${#PIDS[@]} - 1))]}"

    timeout 5s "$CLIENT" --port "$port" --nick alice --message "/nick alice" --hold-sec 2 \
        >"$dir/owner.out" 2>&1 &
    local owner_pid="$!"
    PIDS+=("$owner_pid")
    timeout 2s sleep 0.2
    timeout 5s "$CLIENT" --port "$port" --nick bob --message "/nick alice" --print-received --hold-sec 1 \
        >"$dir/nick.out" 2>&1
    local nick_status=$?
    timeout 5s "$CLIENT" --port "$port" --nick charlie --message "/msg nobody secret" \
        --print-received --hold-sec 1 >"$dir/msg.out" 2>&1
    local msg_status=$?
    local nick_ok=0 msg_ok=0 alive=0
    check_line "error: nick taken" "$dir/nick.out" && nick_ok=1
    check_line "error: no such user: nobody" "$dir/msg.out" && msg_ok=1
    kill -0 "$server_pid" 2>/dev/null && alive=1
    wait "$owner_pid" 2>/dev/null || true
    stop_server "$server_pid" || true
    if [[ "$nick_status" -eq 0 && "$msg_status" -eq 0 && "$nick_ok" -eq 1 && "$msg_ok" -eq 1 && "$alive" -eq 1 ]]; then
        printf '%s command routing: PASS\n' "$mode"
    else
        printf '%s command routing: FAIL nick_status=%s msg_status=%s nick_error=%s msg_error=%s server_alive=%s\n' \
            "$mode" "$nick_status" "$msg_status" "$nick_ok" "$msg_ok" "$alive"
        return 1
    fi
}

run_reaping_check() {
    local port=9411 log="$TMP_DIR/reaping.log"
    start_server v1 "$port" "$log"
    local server_pid="${PIDS[$((${#PIDS[@]} - 1))]}"
    local i
    for i in $(seq 1 200); do
        timeout 3s "$CLIENT" --port "$port" --message /quit >/dev/null 2>&1 || true
    done
    timeout 2s sleep 0.2
    local threads
    threads="$(awk '/^Threads:/ {print $2}' "/proc/$server_pid/status" 2>/dev/null || true)"
    if [[ -n "$threads" && "$threads" -lt 10 ]]; then
        printf 'v1 thread reaping: PASS Threads=%s\n' "$threads"
    else
        printf 'v1 thread reaping: FAIL Threads=%s\n' "${threads:-missing}"
        stop_server "$server_pid" || true
        return 1
    fi
    stop_server "$server_pid" || true
}

run_accept_limit_check() {
    local mode="$1" port="$2"
    local dir="$TMP_DIR/limit-$mode"
    mkdir -p "$dir"
    bash -c 'ulimit -n 32; exec "$1" --port "$2" --mode "$3" --threads 8' \
        _ "$SERVER" "$port" "$mode" >"$dir/server.log" 2>&1 &
    PIDS+=("$!")
    local server_pid="$!"
    timeout 2s sleep 0.5
    local clients=() i
    for i in $(seq 1 50); do
        timeout 8s "$CLIENT" --port "$port" --hold-sec 2 >/dev/null 2>&1 &
        clients+=("$!")
        PIDS+=("$!")
    done
    for i in "${clients[@]}"; do
        wait "$i" 2>/dev/null || true
    done
    timeout 5s "$CLIENT" --port "$port" --nick fresh --message /ping --print-received --hold-sec 1 \
        >"$dir/fresh.out" 2>&1
    local ping_status=$? alive=0
    kill -0 "$server_pid" 2>/dev/null && alive=1
    if [[ "$ping_status" -eq 0 && "$alive" -eq 1 ]] && check_line pong "$dir/fresh.out"; then
        printf '%s accept limit: PASS\n' "$mode"
    else
        printf '%s accept limit: FAIL ping_status=%s server_alive=%s\n' "$mode" "$ping_status" "$alive"
        tail -n 20 "$dir/server.log"
        stop_server "$server_pid" || true
        return 1
    fi
    stop_server "$server_pid" || true
}

if [[ ! -x "$SERVER" || ! -x "$CLIENT" ]]; then
    echo "missing build binaries" >&2
    exit 2
fi

status=0
run_command_checks v1 9412 || status=1
run_command_checks v2 9413 || status=1
run_reaping_check || status=1
run_accept_limit_check v1 9414 || status=1
run_accept_limit_check v2 9415 || status=1
exit "$status"
