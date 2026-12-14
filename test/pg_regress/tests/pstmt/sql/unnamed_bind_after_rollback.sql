\pset format unaligned
\pset tuples_only on
\set VERBOSITY sqlstate
-- A rollback parsed on the backend replaces the cached unnamed statement.
BEGIN;
SELECT $1::integer \bind '7'
\g
SELECT $1::integer \bind ''
\g
ROLLBACK \bind
\g
SELECT 42;
-- The new statement must also be used when Parse and Bind arrive separately.
BEGIN;
SELECT $1::integer \bind '7'
\g
SELECT $1::integer \bind ''
\g
ROLLBACK \parse ''
\bind_named ''
\g
SELECT 42;
