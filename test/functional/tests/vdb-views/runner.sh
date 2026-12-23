#!/bin/bash

set -uex

CONF=/tmp/vdb-views.conf
VIEW=$(sed -n '/^CREATE OR REPLACE VIEW odyssey.servers AS$/,/^    );$/p' /build_dir/scripts/vdb-views.sql)

for mode in session transaction; do
	sed "0,/pool \"session\"/s//pool \"$mode\"/" /tests/vdb-views/conf.conf > "$CONF"
	/usr/bin/odyssey "$CONF"
	sleep 1

	# Execute the shipped view definition, keeping both remote connections
	# alive in the same PostgreSQL session.
	psql -h 127.0.0.1 -p 5432 -U postgres -d postgres -v ON_ERROR_STOP=1 <<SQL
BEGIN;
CREATE EXTENSION IF NOT EXISTS dblink;
CREATE SCHEMA odyssey;
SELECT dblink_connect('odyssey', 'host=127.0.0.1 port=6432 user=console dbname=console');
$VIEW
DO \$\$BEGIN
    IF EXISTS (SELECT * FROM odyssey.servers) THEN
        RAISE EXCEPTION 'expected empty servers view';
    END IF;
END\$\$;
SELECT dblink_connect('app', 'host=127.0.0.1 port=6432 user=postgres dbname=postgres');
SELECT dblink_exec('app', 'BEGIN');
SELECT * FROM dblink('app', 'SELECT 1') AS t(i int);
DO \$\$BEGIN
    IF (SELECT count(*) FROM odyssey.servers
        WHERE state = 'active' AND wait = 0 AND wait_us = 0
          AND connect_time IS NULL AND request_time IS NULL) <> 1 THEN
        RAISE EXCEPTION 'expected active server row';
    END IF;
END\$\$;
SELECT dblink_exec('app', 'ROLLBACK');
SELECT dblink_disconnect('app');
SELECT dblink_disconnect('odyssey');
ROLLBACK;
SQL
	ody-stop
done
