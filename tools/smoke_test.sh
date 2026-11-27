#!/usr/bin/env bash
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
SERVER_BIN="$ROOT_DIR/build/tcp_chat_server"
CLIENT_BIN="$ROOT_DIR/build/simple_client"
TMP_ROOT="$(mktemp -d -t tcp_chat_smoke.XXXXXX)"
BG_PIDS=()
LISTENER_PIDS=()
SERVER_PID=""

cleanup() {
    for pid in "${BG_PIDS[@]:-}"; do
        kill -KILL "$pid" 2>/dev/null || true
    done
    if [[ -n "$SERVER_PID" ]]; then
        kill -KILL "$SERVER_PID" 2>/dev/null || true
    fi
    rm -rf "$TMP_ROOT"
}
trap cleanup EXIT INT TERM

declare -A RESULT_V1 RESULT_V2 EVIDENCE_V1 EVIDENCE_V2

is_alive() { kill -0 "$1" 2>/dev/null; }
bounded_sleep() { timeout 10s sleep "$1"; }
run_client() { timeout 12s "$CLIENT_BIN" "$@"; }

record() {
    local mode="$1" test="$2" result="$3" evidence="$4"
    if [[ "$mode" == v1 ]]; then
        RESULT_V1["$test"]="$result"
        EVIDENCE_V1["$test"]="$evidence"
    else
        RESULT_V2["$test"]="$result"
        EVIDENCE_V2["$test"]="$evidence"
    fi
}

line_present() { grep -Fx -- "$1" "$2" >/dev/null 2>&1; }
line_absent() { ! grep -Fx -- "$1" "$2" >/dev/null 2>&1; }

start_listener() {
    local port="$1" nick="$2" hold="$3" output="$4"
    timeout --foreground --signal=TERM --kill-after=1s 10s \
        "$CLIENT_BIN" --port "$port" --nick "$nick" --print-received \
        --hold-sec "$hold" >"$output" 2>&1 &
    BG_PIDS+=("$!")
    LISTENER_PIDS+=("$!")
}

stop_pid() {
    local pid="$1"
    local waited=0
    kill -INT "$pid" 2>/dev/null || true
    while is_alive "$pid" && [[ "$waited" -lt 30 ]]; do
        bounded_sleep 0.1
        waited=$((waited + 1))
    done
}

stop_listeners() {
    local pid
    for pid in "${LISTENER_PIDS[@]:-}"; do
        stop_pid "$pid"
    done
    LISTENER_PIDS=()
}

start_server() {
    local mode="$1" port="$2" log="$3"
    if [[ "$mode" == v2 ]]; then
        timeout --foreground --signal=SIGINT --kill-after=2s 90s \
            "$SERVER_BIN" --port "$port" --mode "$mode" --threads 8 >"$log" 2>&1 &
    else
        timeout --foreground --signal=SIGINT --kill-after=2s 90s \
            "$SERVER_BIN" --port "$port" --mode "$mode" >"$log" 2>&1 &
    fi
    SERVER_PID="$!"
    BG_PIDS+=("$SERVER_PID")
    bounded_sleep 0.5
}

finish_server() {
    local result=clean waited=0
    if [[ -n "$SERVER_PID" ]] && is_alive "$SERVER_PID"; then
        kill -INT "$SERVER_PID" 2>/dev/null || true
        while is_alive "$SERVER_PID" && [[ "$waited" -lt 50 ]]; do
            bounded_sleep 0.1
            waited=$((waited + 1))
        done
        if is_alive "$SERVER_PID"; then
            kill -KILL "$SERVER_PID" 2>/dev/null || true
            result=SIGKILL
        fi
    fi
    echo "$result"
}

run_mode() {
    local mode="$1" port="$2"
    local dir="$TMP_ROOT/$mode"
    mkdir -p "$dir"
    start_server "$mode" "$port" "$dir/server.log"

    start_listener "$port" bob 6 "$dir/t1-bob.out"
    bounded_sleep 0.5
    run_client --port "$port" --nick alice --message hello >/dev/null 2>&1
    if line_present "alice: hello" "$dir/t1-bob.out"; then
        record "$mode" T1 PASS "alice: hello"
    else
        record "$mode" T1 FAIL "missing exact line alice: hello"
    fi
    stop_listeners

    start_listener "$port" bob 6 "$dir/t2-bob.out"
    bounded_sleep 0.5
    run_client --port "$port" --nick alice --message /ping --print-received --hold-sec 2 \
        >"$dir/t2-alice.out" 2>&1
    if line_present pong "$dir/t2-alice.out" && line_absent pong "$dir/t2-bob.out"; then
        record "$mode" T2 PASS "pong (alice only)"
    else
        record "$mode" T2 FAIL "alice=$(grep -Fx pong "$dir/t2-alice.out" 2>/dev/null || true); bob=$(grep -Fx pong "$dir/t2-bob.out" 2>/dev/null || true)"
    fi
    stop_listeners

    start_listener "$port" bob 6 "$dir/t3-bob.out"
    start_listener "$port" carol 6 "$dir/t3-carol.out"
    bounded_sleep 0.5
    run_client --port "$port" --nick alice --message "/msg bob hi" --print-received --hold-sec 2 \
        >"$dir/t3-alice.out" 2>&1
    local private_line
    private_line="$(grep -Fx 'alice: hi' "$dir/t3-bob.out" 2>/dev/null | head -n 1)"
    if [[ -n "$private_line" ]] && line_absent "alice: hi" "$dir/t3-carol.out"; then
        record "$mode" T3 PASS "$private_line"
    else
        record "$mode" T3 FAIL "bob=${private_line:-<missing>}; carol=$(grep -Fx 'alice: hi' "$dir/t3-carol.out" 2>/dev/null || true)"
    fi
    stop_listeners

    start_listener "$port" bob 20 "$dir/t4-bob.out"
    start_listener "$port" carol 20 "$dir/t4-carol.out"
    bounded_sleep 0.5
    local bob_pid="${BG_PIDS[$((${#BG_PIDS[@]} - 2))]}"
    stop_pid "$bob_pid"
    run_client --port "$port" --nick alice --message "after bob left" >/dev/null 2>&1
    if line_present "alice: after bob left" "$dir/t4-carol.out" && is_alive "$SERVER_PID"; then
        record "$mode" T4 PASS "alice: after bob left; server alive"
    else
        record "$mode" T4 FAIL "carol=$(grep -Fx 'alice: after bob left' "$dir/t4-carol.out" 2>/dev/null || true); server_alive=$(is_alive "$SERVER_PID" && echo yes || echo no)"
    fi

    run_client --port "$port" --nick alice --message "/msg bob hi" --print-received --hold-sec 2 \
        >"$dir/t4b-alice.out" 2>&1
    local dead_reply
    dead_reply="$(awk 'NF { print; exit }' "$dir/t4b-alice.out")"
    if is_alive "$SERVER_PID"; then
        record "$mode" T4b PASS "${dead_reply:-<no reply>}"
    else
        record "$mode" T4b FAIL "server is not alive; reply=${dead_reply:-<none>}"
    fi
    stop_listeners

    run_client --port "$port" --nick dave --message /quit --hold-sec 2 >/dev/null 2>&1
    local quit_client
    start_listener "$port" erin 1 "$dir/t5-erin.out"
    bounded_sleep 0.5
    quit_client="$(is_alive "$SERVER_PID" && echo alive || echo dead)"
    if [[ "$quit_client" == alive ]] && is_alive "${BG_PIDS[$((${#BG_PIDS[@]} - 1))]}"; then
        record "$mode" T5 PASS "server alive; new client connected"
    else
        record "$mode" T5 FAIL "server=$quit_client; new client not connected"
    fi
    stop_listeners

    local stress_pids=() i
    for i in $(seq 1 50); do
        timeout 20s "$CLIENT_BIN" --port "$port" --count 100 >/dev/null 2>&1 &
        stress_pids+=("$!")
        BG_PIDS+=("$!")
    done
    for i in "${stress_pids[@]}"; do
        wait "$i" 2>/dev/null || true
    done
    run_client --port "$port" --nick fresh --message /ping --print-received --hold-sec 1 \
        >"$dir/t6-fresh.out" 2>&1
    if is_alive "$SERVER_PID" && line_present pong "$dir/t6-fresh.out"; then
        record "$mode" T6 PASS "pong; server alive"
    else
        record "$mode" T6 FAIL "fresh=$(grep -Fx pong "$dir/t6-fresh.out" 2>/dev/null || true); server_alive=$(is_alive "$SERVER_PID" && echo yes || echo no)"
    fi

    local shutdown_result
    shutdown_result="$(finish_server)"
    if [[ "$shutdown_result" == clean ]]; then
        record "$mode" Shutdown PASS "exited cleanly"
    else
        record "$mode" Shutdown FAIL "required SIGKILL (shutdown hang)"
    fi
}

if [[ ! -x "$SERVER_BIN" || ! -x "$CLIENT_BIN" ]]; then
    echo "Required binaries are missing: $SERVER_BIN and/or $CLIENT_BIN" >&2
    exit 2
fi

run_mode v1 9101
run_mode v2 9102

printf '\nTest | v1 | v2 | PASS/FAIL | evidence\n'
printf '%s\n' '--- | --- | --- | --- | ---'
for test in T1 T2 T3 T4 T4b T5 T6 Shutdown; do
    v1="${RESULT_V1[$test]:-UNCLEAR}"
    v2="${RESULT_V2[$test]:-UNCLEAR}"
    overall=PASS
    [[ "$v1" == PASS && "$v2" == PASS ]] || overall=FAIL
    printf '%s | %s | %s | %s | v1: %s; v2: %s\n' \
        "$test" "$v1" "$v2" "$overall" \
        "${EVIDENCE_V1[$test]:-not recorded}" "${EVIDENCE_V2[$test]:-not recorded}"
done

printf '\nServer log tails for failed checks:\n'
for mode in v1 v2; do
    failed=0
    for test in T1 T2 T3 T4 T4b T5 T6 Shutdown; do
        [[ "$mode" == v1 && "${RESULT_V1[$test]:-PASS}" != PASS ]] && failed=1
        [[ "$mode" == v2 && "${RESULT_V2[$test]:-PASS}" != PASS ]] && failed=1
    done
    if [[ "$failed" -eq 1 ]]; then
        echo "[$mode]"
        tail -n 40 "$TMP_ROOT/$mode/server.log"
    fi
done

exit_code=0
for test in T1 T2 T3 T4 T4b T5 T6 Shutdown; do
    [[ "${RESULT_V1[$test]:-FAIL}" == PASS && "${RESULT_V2[$test]:-FAIL}" == PASS ]] || exit_code=1
done
exit "$exit_code"