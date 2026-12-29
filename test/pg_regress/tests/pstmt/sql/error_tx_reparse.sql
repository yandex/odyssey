-- A Parse in a failed transaction is answered by the backend itself:
-- regular statements get the true 25P02, transaction exit statements
-- are re-registered and run. a Bind of a registration destroyed by a
-- failed re-parse also answers 25P02 (not 26000), matching PG-direct.
\pset format unaligned
BEGIN;
SELECT 1 / 0;
-- regular statement, not registered on the backend: the backend
-- rejects the Parse with the true 25P02
select 'reparse_notcached' as v \parse ''
ROLLBACK;
-- cache the statement on the backend in a healthy transaction, both
-- under a named reference and in the unnamed slot
select 'reparse_cached' as v \parse cached_named
\bind_named cached_named \g
BEGIN;
SELECT 1 / 0;
-- the same text re-parsed unnamed: the statement resolves to the
-- same cached pstmt registration, odyssey deregisters it with an
-- hidden Close and re-parses, the backend answers with the true
-- 25P02 (not a virtual ParseComplete)
select 'reparse_cached' as v \parse ''
-- the registration was destroyed by the hidden Close, but the
-- client still tracks cached_named: the Bind re-registers or is
-- rejected - in a failed transaction a regular statement is rejected
-- with 25P02 again, never 26000
\bind_named cached_named \g
-- transaction exit statements are re-registered and the Bind runs
ROLLBACK \parse ''
\bind_named '' \g
select 'healthy' as state;
-- the client map still tracks the named statement: after the
-- self-heal it binds and runs again
\bind_named cached_named \g
