#!/usr/bin/env bash

set -ex

CONF=/tests/reload_rule_settings/config.conf
CONNSTR='host=localhost port=6432 dbname=postgres user=postgres application_name=probe'

/usr/bin/odyssey $CONF
sleep 1

test "$(psql "$CONNSTR" -Atc 'show application_name')" = probe

# neither setting may need any other change to the rule
sed -i 's/application_name_add_host no/application_name_add_host yes/' $CONF
kill -s HUP $(pidof odyssey)
sleep 1

psql "$CONNSTR" -Atc 'show application_name' | grep '^probe - '

sed -i 's/^\t\tlog_query no/\t\tlog_query yes/' $CONF
kill -s HUP $(pidof odyssey)
sleep 1

psql "$CONNSTR" -c 'select 424242'
sleep 1
grep 424242 /var/log/odyssey.log

ody-stop
