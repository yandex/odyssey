#!/bin/bash

set -e

load_soft_oom_force() {
    PGCONNECT_TIMEOUT=5 psql -X -v ON_ERROR_STOP=1 -h localhost -p 6432 -U console -d console -c 'LOAD soft_oom_force'
}

query_odyssey() {
    local output

    if output=$(PGCONNECT_TIMEOUT=5 psql -X -v ON_ERROR_STOP=1 -h localhost -p 6432 -U postgres -d postgres -c 'SELECT 1' 2>&1); then
        return 0
    fi

    printf 'new connection was not accepted, got:\n%s\n' "$output" >&2
    return 1
}

assert_soft_oom() {
    local output

    if output=$(PGCONNECT_TIMEOUT=5 psql -X -v ON_ERROR_STOP=1 -h localhost -p 6432 -U postgres -d postgres -c 'SELECT 1' 2>&1); then
        echo 'new connection was accepted during soft OOM' >&2
        return 1
    fi

    if [[ "$output" != *"soft out of memory"* ]]; then
        printf 'expected soft OOM, got:\n%s\n' "$output" >&2
        return 1
    fi

    return 0
}

assert_connection_dropped() {
    local rc=0

    wait "$client_pid" || rc=$?
    client_pid=

    if [[ "$rc" == 124 ]] || ! grep -q 'FATAL:.*57P01' "$client_log"; then
        echo 'expected existing connection to be dropped' >&2
        cat "$client_log" >&2
        return 1
    fi
}

start_long_query() {
    local i

    LC_ALL=C PGCONNECT_TIMEOUT=5 timeout 20s \
        psql -X -v ON_ERROR_STOP=1 -v VERBOSITY=verbose \
        -h 127.0.0.1 -p 6432 -U postgres -d postgres \
        -c 'SELECT pg_sleep(30) /* soft_oom_wakeup_probe */' \
        >"$client_log" 2>&1 &
    client_pid=$!

    for ((i = 0; i < 50; i++)); do
        if [[ $(PGCONNECT_TIMEOUT=5 psql -X -At -v ON_ERROR_STOP=1 \
            -h 127.0.0.1 -p 5432 -U postgres -d postgres -c "
                SELECT 1 FROM pg_stat_activity
                WHERE state = 'active'
                  AND wait_event = 'PgSleep'
                  AND query LIKE 'SELECT pg_sleep(30) /* soft_oom_wakeup_probe */%'
                LIMIT 1
            ") == 1 ]]; then
            return 0
        fi
        sleep 0.1
    done

    echo 'pg_sleep did not start' >&2
    cat "$client_log" >&2
    return 1
}

client_log=$(mktemp)
client_pid=
trap 'if [[ -n "$client_pid" ]]; then kill "$client_pid" 2>/dev/null || true; fi; rm -f -- "$client_log"' EXIT

ody-start /tests/soft-oom/conf.conf
query_odyssey

start_long_query
load_soft_oom_force
assert_soft_oom
assert_connection_dropped

load_soft_oom_force
query_odyssey