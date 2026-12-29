-- Repeated unnamed ROLLBACK cycles in failed transactions must reuse
-- the same cached backend registration: a re-parse in a failed
-- transaction closes and re-registers the statement under the same
-- odyssey_pstmt name instead of leaking a fresh registration per cycle.
\pset format unaligned
ROLLBACK \parse ''
\bind_named '' \g
BEGIN;
SELECT 1 / 0;
ROLLBACK \parse ''
\bind_named '' \g
BEGIN;
SELECT 1 / 0;
ROLLBACK \parse ''
\bind_named '' \g
BEGIN;
SELECT 1 / 0;
ROLLBACK \parse ''
\bind_named '' \g
BEGIN;
SELECT 1 / 0;
ROLLBACK \parse ''
\bind_named '' \g
BEGIN;
SELECT 1 / 0;
ROLLBACK \parse ''
\bind_named '' \g
SELECT count(*) AS rollback_registrations
FROM pg_prepared_statements
WHERE statement LIKE 'ROLLBACK%';
