-- restore a possible leftover rewrite from a previous run and reload,
-- so a rerun starts from the configured SPIFFE ID even when the
-- previous run (or a failed one) left the rewritten value behind
\! sed -i 's|spiffe://regress-test/ns/test/sa/wrong|spiffe://regress-test/ns/test/sa/good|' "${PGTEST_CONF:-/home/postgres/regress/conf/tls_spiffe}"
\! pgrep -x odyssey | xargs -r kill -HUP
\! sleep 2

-- stage the client certificates for libpq: git does not preserve the
-- 0600 mode the key file must have, so copy with fresh permissions
\! rm -rf /tmp/odyssey-tls-spiffe && mkdir -p /tmp/odyssey-tls-spiffe && cp "${PGTEST_DIR:-/home/postgres/regress/tests/tls_spiffe}"/certs/* /tmp/odyssey-tls-spiffe/ && chmod 600 /tmp/odyssey-tls-spiffe/*.key

-- the certificate users connect to the backend as themselves, so
-- current_user shows the authenticated route user
DO $do$
DECLARE
    rolename text;
BEGIN
    FOR rolename IN SELECT rolname FROM pg_roles
                    WHERE rolname IN ('spiffe_user', 'legacy_user')
    LOOP
        EXECUTE format('DROP ROLE %I', rolename);
    END LOOP;
END
$do$;
CREATE ROLE spiffe_user LOGIN;
CREATE ROLE legacy_user LOGIN;

-- the configured SPIFFE ID is accepted
\connect "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/spiffe-good.crt sslkey=/tmp/odyssey-tls-spiffe/client.key"
SELECT current_user;

-- a different SPIFFE ID is rejected
\! psql "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/spiffe-wrong.crt sslkey=/tmp/odyssey-tls-spiffe/client.key" -c "SELECT current_user"

-- an SVID with two URI SANs is rejected
\! psql "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/spiffe-2uri.crt sslkey=/tmp/odyssey-tls-spiffe/client.key" -c "SELECT current_user"

-- a CN-only certificate is rejected by the auth_spiffe_id route
\! psql "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/legacy.crt sslkey=/tmp/odyssey-tls-spiffe/client.key" -c "SELECT current_user"

-- no client certificate at all is rejected
\! psql "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-ca sslrootcert=/tmp/odyssey-tls-spiffe/root.crt" -c "SELECT current_user"

-- the legacy auth_common_name route still works
\connect "host=127.0.0.1 port=6432 dbname=postgres user=legacy_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/legacy.crt sslkey=/tmp/odyssey-tls-spiffe/client.key"
SELECT current_user;

-- the legacy route does not accept an SVID without a CN
\! psql "host=127.0.0.1 port=6432 dbname=postgres user=legacy_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/spiffe-good.crt sslkey=/tmp/odyssey-tls-spiffe/client.key" -c "SELECT current_user"

-- swap the configured SPIFFE ID and reload; the autoconf override
-- only merges global options, so rewrite the route in the config file
-- odyssey re-reads on SIGHUP
\! sed -i 's|spiffe://regress-test/ns/test/sa/good|spiffe://regress-test/ns/test/sa/wrong|' "${PGTEST_CONF:-/home/postgres/regress/conf/tls_spiffe}"
\! pgrep -x odyssey | xargs -r kill -HUP
\! sleep 2

-- the old SPIFFE ID is rejected after the reload
\! psql "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/spiffe-good.crt sslkey=/tmp/odyssey-tls-spiffe/client.key" -c "SELECT current_user"

-- the new SPIFFE ID is accepted after the reload
\connect "host=127.0.0.1 port=6432 dbname=postgres user=spiffe_user sslmode=verify-full sslrootcert=/tmp/odyssey-tls-spiffe/root.crt sslcert=/tmp/odyssey-tls-spiffe/spiffe-wrong.crt sslkey=/tmp/odyssey-tls-spiffe/client.key"
SELECT current_user;
