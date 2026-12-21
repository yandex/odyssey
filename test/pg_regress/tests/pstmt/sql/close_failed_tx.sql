-- Closing a prepared statement still updates the client map in an aborted transaction.
\pset format unaligned
select 42 as v \parse close_failed_tx_pstmt

BEGIN;
SELECT 1 / 0;
\close_prepared close_failed_tx_pstmt
ROLLBACK;

select 43 as v \parse close_failed_tx_pstmt
\bind_named close_failed_tx_pstmt
\g
