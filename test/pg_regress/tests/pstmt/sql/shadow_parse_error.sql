-- a prepared statement which can not be re-parsed on another backend
-- returns the error to the client and keeps the connection alive
\set VERBOSITY sqlstate
create table shadow_parse_tbl(id int);

select id from shadow_parse_tbl \parse shadow_parse_stmt

-- move to another backend: terminate the current one directly in
-- postgres and wait for it to exit; the next query gets another backend
select pg_backend_pid() as old_pid \gset
\setenv OLD_PID :old_pid
\! psql "host=localhost port=5432 user=postgres dbname=postgres" -Atqc "select pg_terminate_backend($OLD_PID, 10000)"
select pg_backend_pid() <> :old_pid as switched;

drop table shadow_parse_tbl;

-- the error comes from the Parse odyssey sends before the Bind
\bind_named shadow_parse_stmt
\g
select 1 as alive;

BEGIN;
\bind_named shadow_parse_stmt
\g
select 1 as aborted;
ROLLBACK;

-- the rest of the pipeline is skipped up to the Sync
\startpipeline
select 2 as before_error \bind \sendpipeline
\bind_named shadow_parse_stmt \sendpipeline
select 3 as skipped \bind \sendpipeline
\syncpipeline
select 4 as after_sync \bind \sendpipeline
\endpipeline

-- the failed statement is not considered prepared on the backend
create table shadow_parse_tbl(id int);
insert into shadow_parse_tbl values (7);
\bind_named shadow_parse_stmt
\g

drop table shadow_parse_tbl;
