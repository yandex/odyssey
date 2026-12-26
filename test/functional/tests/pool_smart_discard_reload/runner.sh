#!/usr/bin/env bash
set -euo pipefail

conf=$(mktemp)
trap 'rm -f "$conf"' EXIT
cp /tests/pool_smart_discard_reload/config.conf "$conf"
ody-start "$conf"

sql() {
	psql -XqAt -v ON_ERROR_STOP=1 -h 127.0.0.1 -p 6432 -U postgres -d postgres -c "$1"
}

# DISCARD TEMP must clear the table between clients on the same backend.
check_discard() {
	local pid result
	pid=$(sql 'CREATE TEMP TABLE IF NOT EXISTS marker (id int); SELECT pg_backend_pid()')
	result=$(sql "SELECT pg_backend_pid(), to_regclass('pg_temp.marker') IS NULL")
	if [[ "$result" != "$pid|$1" ]]; then
		echo "Expected backend|discarded = $pid|$1, got $result" >&2
		exit 1
	fi
}

reload() {
	sed -i "s/pool_smart_discard .*/pool_smart_discard $1/" "$conf"
	psql -X -v ON_ERROR_STOP=1 -h 127.0.0.1 -p 6432 -U console -d console -c RELOAD
}

check_discard f
reload yes
check_discard t
reload no
check_discard f
