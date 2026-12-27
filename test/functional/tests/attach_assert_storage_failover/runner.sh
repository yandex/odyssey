#!/bin/bash

# regression test for the od_frontend_cleanup(OD_EATTACH) assert
#
# a failed attach attempt leaves its server attached to the client
# for error forwarding; the next storage of a failover listen drops
# it before the next attempt, but when no endpoint survives the host
# filter not a single attempt is made - the stale server used to be
# left hanging on the client and od_assert(server == NULL) fired in
# the cleanup, crashing the whole odyssey process

set -ex

/usr/bin/odyssey /tests/attach_assert_storage_failover/odyssey.conf

timeout 5 bash -c '
until pg_isready -h localhost -p 9432 -U postgres -d postgres; do
  echo "Wait for odyssey on 9432..."
  sleep 0.1
done
'

# the first connection marks all of the storage endpoints dead

psql 'host=localhost port=9432 user=postgres dbname=postgres' -c 'SELECT 1' 2>/dev/null && {
    cat /var/log/odyssey.log
    echo "FAIL: connection through dead storages must not succeed"
    exit 1
}

# the second connection hits the empty candidate list path:
# the single-endpoint storage is tried again (its server stays
# attached after the connect failure), while every endpoint of the
# multi-endpoint storage is dead and recently marked, so the host
# filter selects none of them

psql 'host=localhost port=9432 user=postgres dbname=postgres' -c 'SELECT 1' 2>/dev/null && {
    cat /var/log/odyssey.log
    echo "FAIL: connection through dead storages must not succeed"
    exit 1
}

for i in $(seq 1 3); do
    psql 'host=localhost port=9432 user=postgres dbname=postgres' -c "SELECT $i" 2>/dev/null && {
        cat /var/log/odyssey.log
        echo "FAIL: connection $i through dead storages must not succeed"
        exit 1
    }
done

# odyssey must survive the failed attach attempts

ODYPID=$(cat /var/run/odyssey.pid)
kill -0 "$ODYPID" || {
    cat /var/log/odyssey.log
    echo "FAIL: odyssey must survive failed attach attempts"
    exit 1
}

ody-stop
