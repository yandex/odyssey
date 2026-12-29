-- a prepared ROLLBACK created in a failed transaction survives a backend switch
DROP TABLE IF EXISTS rollback_error_tx_switch;
CREATE TABLE rollback_error_tx_switch (i integer PRIMARY KEY);
INSERT INTO rollback_error_tx_switch VALUES (1);

BEGIN;
SELECT pg_backend_pid() AS old_pid \gset
INSERT INTO rollback_error_tx_switch VALUES (1);
ROLLBACK \parse rollback_error_tx_stmt
\bind_named rollback_error_tx_stmt
\g

-- Drop the idle backend through Odyssey's console.
\! psql "host=localhost port=6432 user=postgres dbname=console" -Atqc "drop servers postgres_server"
-- Idle servers marked offline are closed by router cleanup.
\! sleep 1

BEGIN READ ONLY;
SELECT pg_backend_pid() <> :old_pid AS switched,
       current_setting('transaction_read_only') AS read_only;
\bind_named rollback_error_tx_stmt
\g

BEGIN;
UPDATE rollback_error_tx_switch SET i = 2 WHERE i = 1;
COMMIT;
SELECT i FROM rollback_error_tx_switch;
DROP TABLE rollback_error_tx_switch;
