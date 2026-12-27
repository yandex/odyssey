# Soft OOM support
*since 1.5.1*

Sometimes, even when using a connection pooler, you may encounter
Out Of Memory (OOM) situations on the PostgreSQL server. In such
cases, it is advisable to temporarily suspend accepting new connections
until PostgreSQL’s memory consumption returns to a normal level.
To address this, we have implemented a "soft OOM" mechanism, which is
described in detail below. This mechanism helps prevent further
overloading the database by gracefully managing new connection attempts
during memory pressure events.

Soft OOM makes sense only for connections that is not local, that means,
that Odyssey console will still works when your host is in OOM state.

----

## Configuration

First of all you will need describe memory limitations with `soft_oom_*`
options at the root of [configuration](../configuration/overview.md):

```plaintext

# for specified process
soft_oom_process "postgres"
soft_oom_limit 750MB

# for whole system
soft_oom_limit 750MB

# top memory consumers terminating
soft_oom_limit 750MB

soft_oom_process_drop_signal "SIGTERM"
soft_oom_process_drop_max_rate 2

soft_oom_client_drop_percent 5
soft_oom_client_drop_max_count 100

# pressure and reclaim criteria (can be used without soft_oom_limit)
soft_oom_psi_threshold 15
soft_oom_io_threshold 50
soft_oom_reclaim_window_ms 15s
soft_oom_kswapd_threshold 50
soft_oom_activation_mode "all"
```

Soft OOM becomes active when the enabled criteria fire, combined by
`soft_oom_activation_mode` (`oneof` - OR by default, `all` - AND):

* `soft_oom_limit` — memory consumption (system-wide or of the process
  from `soft_oom_process`) reaches the limit;
* `soft_oom_psi_threshold` — memory pressure stalls (`full avg10` from
  `/proc/pressure/memory`, kernel 4.20+) exceed the threshold, percent of time;
* `soft_oom_io_threshold` — io pressure stalls (`full avg10` from
  `/proc/pressure/io`) exceed the threshold, percent of time;
* `soft_oom_reclaim_window_ms` — the kernel is actively reclaiming pages
  (`pgscan*` counters from `/proc/vmstat` keep growing), like oomd's
  `memory_reclaim` detector;
* `soft_oom_kswapd_threshold` — average kswapd CPU usage over
  `soft_oom_kswapd_window_ms` exceeds the threshold, like oomd's
  `kswapd_cpu_above` detector.

For example, `soft_oom_psi_threshold 15` + `soft_oom_io_threshold 50` +
`soft_oom_kswapd_threshold 50` + `soft_oom_activation_mode "all"` mirrors an oomd
detector like `time_15_mem15_vda50_kswap50`.

After that, all new connections to `db.user` will be answered by Odyssey
itself when process described in `soft_oom_process` reached limit by
total memory consumption:

```bash
psql 'host=localhost port=6432 user=postgres dbname=postgres sslmode=disable' -c 'select 42'
psql: error: connection to server at "localhost" (::1), port 6432 failed: Connection refused
	Is the server running on that host and accepting TCP/IP connections?
connection to server at "localhost" (127.0.0.1), port 6432 failed: FATAL:  odyssey: cbde8d0203caf: soft out of memory
```

While soft OOM is active Odyssey also stops opening new server-side
connections for remote storages: existing client connections that need
a new backend link (for example, in transaction pooling mode) get the
same `soft out of memory` error and are dropped, and the periodic
`min_pool_size` preconnect does not refill the pools. Cancel requests
are still forwarded to the server, and the local Odyssey console keeps
working.