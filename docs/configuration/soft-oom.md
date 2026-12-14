# Soft OOM options

See [soft OOM feature](../features/soft-oom.md) for more about soft OOM.

While soft OOM is active Odyssey rejects new client connections for
remote storages, stops opening new server-side connections (existing
clients that try to get a backend link get `soft out of memory` error)
and does not run the periodic `min_pool_size` preconnect. Cancel
requests and the local console are not affected.

## **soft_oom_limit**
*size*

Max memory consumption. Supports prefixes B/KB/MB/GB

`soft_oom_limit 750MB`

## **soft_oom_process**
*string*

Process name to monitor memory consumption.
Matching by substring in exe path.
Max length - 256

`soft_oom_process "postgres"`

## **soft_oom_check_interval_ms**
*integer*

Pause interval between memory consumption checks in milliseconds.
Default: 1000

`soft_oom_check_interval_ms 500`

## **soft_oom_process_drop_signal**
*string*

Name of the signal to send to processes
Accept unix names like SIGTERM, SIGKILL

Default: SIGTERM

`soft_oom_process_drop_signal "SIGTERM"`

## **soft_oom_process_drop_max_rate**
*integer*

Specify max pids to signal every `soft_oom_check_interval_ms`
Default: 3

`soft_oom_process_drop_max_rate 3`

## **soft_oom_client_drop_percent**
*integer*

Probability, as a percentage from 0 to 100, of selecting each client connection for disconnection during a soft OOM check.
Default: 10

Client connection dropping is enabled by default when `soft_oom_limit` is set and takes effect while soft OOM is active. Set `soft_oom_client_drop_percent` to `0` to disable it.

`soft_oom_client_drop_percent 10`

## *soft_oom_client_drop_max_count*
*integer*

Maximum number of client connections selected for disconnection per soft OOM check, across all routes.
Default: 10

`soft_oom_client_drop_max_count 10`

## **soft_oom_psi_threshold**
*integer*

Threshold (percent from 1 to 100) for the `full avg10` value from `/proc/pressure/memory`.
When memory pressure stays above the threshold, soft OOM becomes active even if `soft_oom_limit` is not reached.
Requires kernel 4.20+ (PSI support, `CONFIG_PSI=y`).

Setting this option enables the PSI memory pressure criterion.

`soft_oom_psi_threshold 10`

## **soft_oom_reclaim_window_ms**
*integer*

Window in milliseconds (supports suffixes like `500ms`, `5s`).
Soft OOM becomes active while the `pgscan*` counters from `/proc/vmstat` are growing within this window,
i.e. while the kernel is actively reclaiming memory (the same signal oomd's `memory_reclaim` plugin uses).

Setting this option enables the kernel reclaim criterion.

`soft_oom_reclaim_window_ms 5000`

## **soft_oom_kswapd_threshold**
*integer*

Average kswapd CPU usage threshold, percent from 1 to 100 (the same signal
oomd's `kswapd_cpu_above` plugin uses: `utime + stime` of all `kswapd*`
processes from `/proc/<pid>/stat`).

Setting this option enables the kswapd criterion.

`soft_oom_kswapd_threshold 50`

## **soft_oom_kswapd_window_ms**
*integer*

Averaging window in milliseconds (supports suffixes like `500ms`, `15s`)
for `soft_oom_kswapd_threshold`. Measured in whole checker ticks, so the
actual window is rounded to a multiple of `soft_oom_check_interval_ms`.
Default: 15000

`soft_oom_kswapd_window_ms 15s`

## **soft_oom_io_threshold**
*integer*

Threshold (percent from 1 to 100) for the `full avg10` value from `/proc/pressure/io`.
Useful together with `soft_oom_psi_threshold` and `soft_oom_activation_mode "all"` to require
that the disk is also under pressure, like oomd detectors do.

Setting this option enables the PSI io pressure criterion.

`soft_oom_io_threshold 50`

## **soft_oom_activation_mode**
*string*

How enabled criteria are combined:
* `oneof` (default) - soft OOM is active when **any** enabled criterion fires (OR);
* `all` - soft OOM is active only when **all** enabled criteria fire at the same time (AND).

`soft_oom_activation_mode "all"`

## example

```plaintext
soft_oom_limit 1GB
soft_oom_process "postgres"
soft_oom_check_interval_ms 500

soft_oom_process_drop_signal "SIGTERM"
soft_oom_process_drop_max_rate 5

soft_oom_client_drop_percent 5
soft_oom_client_drop_max_count 100

soft_oom_psi_threshold 10
soft_oom_reclaim_window_ms 5000
```

Example of an oomd-like detector (memory AND io AND kernel reclaim,
like `time_15_mem15_vda50_kswap50`):

```plaintext
soft_oom_psi_threshold 15
soft_oom_io_threshold 50
soft_oom_reclaim_window_ms 15s
soft_oom_activation_mode "all"

soft_oom_process_drop_signal "SIGTERM"
soft_oom_process_drop_max_rate 3
```
