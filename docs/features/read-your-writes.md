# Read-your-writes consistency

Read-your-writes consistency (RWR) makes a replica wait until it has replayed
writes made by the same client on a primary.

When Odyssey releases a primary backend, it captures the current WAL insert
LSN. Before sending the client's next simple query to a PostgreSQL 19 or newer
backend, Odyssey prepends an internal `WAIT FOR LSN` query. On a standby, the
wait blocks until replay reaches the LSN;
on a primary, `NO_THROW` returns `not in recovery`. Odyssey consumes the
internal query's response and forwards only the client's response. This
supports the simple query protocol. Extended query protocol and fastpath
`FunctionCall` messages do not use RWR consistency.

The wait uses `MODE 'standby_replay'`. Its server-side timeout is the lower of
the applicable `rwr_wait_timeout` and the current operation timeout. Odyssey
sends `NO_THROW`, so expiration of the wait does not fail the client's query;
the query proceeds on the replica. Set `rwr_wait_timeout` to `0` for no
configured limit. A user rule can override the global setting.

Odyssey skips the wait if it has no valid captured LSN, or if the selected
backend is not a supported standby.

Enable RWR for a listen endpoint with [`enable_rwr_consistent`](../configuration/listen.md#enable_rwr_consistent).
Clients can override the initial value with startup `options` or SQL `SET`
when virtual processing is enabled.
