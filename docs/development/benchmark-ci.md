# CI benchmarks

Use `odyssey-worker` to measure the performance of a running Odyssey instance
with `pgbench`. The CI job builds and starts the Odyssey version under test, then
invokes the worker once for each benchmark run.

---

## Benchmark topology

```text
                       [ CI job ]
                            |
                            | builds and starts Odyssey,
                            | then runs the worker
                            v
+-----------------------------+              +--------------------------------+
| Odyssey and worker VM       |              | Load generator VMs             |
| 10.0.1.33                   |              | 10.0.1.5, 10.0.1.16, ...       |
|                             |     gRPC     |                                |
| odyssey-worker <------------+------------->| load-generator-server :9000    |
|      |                      |              |              |                 |
|      |                      |     SQL      |              v                 |
|      |   Odyssey :6432 <----+--------------+-------- pgbench                |
+------+---------+------------+              +--------------------------------+
       |         |
       |         +-- SQL -----------> [ PostgreSQL workload database ]
       +-- Run data ----------------> [ PostgreSQL results database ]
```

The worker checks that each load generator is reachable and that the Odyssey
route exposes the `pgbench` tables. It then starts the generators in parallel
and collects their output. Each generator handles one run at a time.

The worker and all generators need access to Odyssey's SQL port. The worker
also needs access to each generator's gRPC port and a direct connection to the
results database. Odyssey connects to the workload database. The two databases
can share a PostgreSQL instance.

Restrict access to each gRPC port to the worker. `load-generator-server` serves
gRPC without TLS or authentication.

## Prerequisites

- Go 1.26.5 or later to build the worker and the load generator.
- Git, a C compiler, Make, CMake 3.16 or later, Flex, Bison, and OpenSSL headers
  to build Odyssey. See [Running things locally](local-runs.md).
- PostgreSQL for the workload and results databases, and `psql` to inspect
  results. Install the same version of `pgbench` in each generator's `PATH`.

## Build the benchmark tools

Run these commands from the root of the Odyssey checkout that contains
`benchmarks/worker`.

```sh
ODYSSEY_SRC="$PWD"
mkdir -p "$HOME/bin"
(
  cd "$ODYSSEY_SRC/benchmarks/worker"
  go build -o "$HOME/bin/odyssey-worker" .
  go build -o "$HOME/bin/load-generator-server" ./cmd/load-generator-server
)
```

Install `odyssey-worker` on the worker VM and `load-generator-server` on each
generator VM. Use `-help` on either binary to see its options.

## Set up PostgreSQL

Create a dedicated workload database (`benchmark` in this guide) and a results
database (`bench_results`). Run `pgbench -i` directly against the workload
database. This command recreates the `pgbench_*` tables. Make sure the role
Odyssey uses for backend connections can read and write those tables. The
generators run the built-in `tpcb-like` workload.

### Create a local test cluster

Install PostgreSQL and `pgbench` from packages, or build them from source.
The PostgreSQL 17 build below requires a C compiler, Make, Flex, Bison, and
the Readline and zlib development headers.

```sh
git clone --depth=1 --branch REL_17_STABLE https://github.com/postgres/postgres.git "$HOME/postgres"
(
  cd "$HOME/postgres"
  ./configure --prefix="$HOME/postgres/pgsql" --without-icu
  make -j"$(nproc)"
  make install
)
export PATH="$HOME/postgres/pgsql/bin:$PATH"
```

Run the following on the worker VM as an unprivileged user. This example runs
PostgreSQL, Odyssey, and the worker under the same OS account and uses a private
Unix socket directory for connections to PostgreSQL.

```sh
CI_DIR="$HOME/odyssey-ci"
mkdir -p -m 700 "$CI_DIR" "$CI_DIR/locks"
initdb -D "$CI_DIR/pgdata" --auth-local=peer --auth-host=scram-sha-256
cat >> "$CI_DIR/pgdata/postgresql.conf" <<EOF

listen_addresses = ''
port = 5432
unix_socket_directories = '$CI_DIR'
EOF
pg_ctl -D "$CI_DIR/pgdata" -l "$CI_DIR/postgres.log" -w start
createdb -h "$CI_DIR" -p 5432 benchmark
createdb -h "$CI_DIR" -p 5432 bench_results
LC_ALL=C pgbench -i -s 1 -h "$CI_DIR" -p 5432 benchmark
```

### Configure the results database

Set `RESULTS_DATABASE_URL` to the direct connection URI for the results
database. The worker applies its schema at startup. Use a PostgreSQL role
that can create and alter objects in that schema. For the local cluster,
use the same socket and OS account.

```sh
export RESULTS_DATABASE_URL="postgresql:///bench_results?host=$CI_DIR&port=5432&sslmode=disable"
```

## Start the Odyssey version under test

Point `TEST_REPO` at a checkout of the commit to benchmark. The example uses
the checkout from the build step.

```sh
TEST_REPO="$ODYSSEY_SRC"
make -C "$TEST_REPO" build_release
ODYSSEY_COMMIT="$(git -C "$TEST_REPO" rev-parse HEAD)"
```

Use an Odyssey configuration with a route for database `benchmark` and user
`benchmark`. The following configuration connects to the local PostgreSQL
cluster and listens on the worker VM's private IP. Replace the example address
with your VM's address, or use `127.0.0.1` when all processes run on one VM.
Use the sample route with `authentication "none"` on an isolated test network.

```sh
ODYSSEY_HOST=10.0.1.33
ODYSSEY_CONFIG="$CI_DIR/odyssey.conf"
cat > "$ODYSSEY_CONFIG" <<EOF
daemonize no
log_to_stdout yes
enable_online_restart no
bindwith_reuseport no
log_format "%p %t %l %m\n"
locks_dir "$CI_DIR/locks"
unix_socket_dir "$CI_DIR"
unix_socket_mode "0600"

listen {
  host "$ODYSSEY_HOST"
  port 6432
}

storage "backend" {
  type "remote"
  port 5432
}

database "benchmark" {
  user "benchmark" {
    authentication "none"
    storage "backend"
    storage_db "benchmark"
    storage_user "$(id -un)"
    pool "transaction"
    pool_size 16
  }
}
EOF

"$TEST_REPO/build/sources/odyssey" "$ODYSSEY_CONFIG" > "$CI_DIR/odyssey.log" 2>&1 &
```

To verify the setup, run `pgbench` directly from the PostgreSQL host and through
Odyssey from a generator host. Use the same workload for both checks.

```sh
# On the PostgreSQL host, using the local cluster's socket.
LC_ALL=C pgbench -n -h "$CI_DIR" -p 5432 -c 4 -T 10 -P 1 benchmark

# On a generator host, using the Odyssey address.
LC_ALL=C pgbench -n -h 10.0.1.33 -p 6432 -U benchmark -c 4 -T 10 -P 1 benchmark
```

## Start the load generators

Run `load-generator-server` on each generator VM. Set `LC_ALL=C` so `pgbench`
prints the output format the worker expects. If the Odyssey route requires a
password, configure `.pgpass` or `PGPASSFILE` on both the generator and worker
hosts, since the worker also checks the route.

```sh
pgbench --version
LC_ALL=C "$HOME/bin/load-generator-server" -address 10.0.1.5:9000
```

Use the local IP of each generator, such as `10.0.1.16:9000` on the second VM.
`-address` defaults to `:9000`, which listens on all interfaces. For a
single-VM setup, use `127.0.0.1:9000`.

## Run a benchmark

On the worker VM, pass the commit hash of the running Odyssey instance and
readable, nonempty configuration snapshots for Odyssey and the workload
PostgreSQL instance. The worker stores the full contents and their SHA-256
hashes in the results database. Remove secrets from the snapshots before
passing them to the worker. For a PostgreSQL instance configured through
multiple files, you can capture the effective settings from `pg_settings` on
the workload instance.

```sh
"$HOME/bin/odyssey-worker" \
  -agents 10.0.1.5:9000,10.0.1.16:9000 \
  -host "$ODYSSEY_HOST" \
  -port 6432 \
  -db benchmark \
  -user benchmark \
  -clients 4 \
  -duration 60 \
  -progress 1 \
  -commit-hash "$ODYSSEY_COMMIT" \
  -stand main \
  -odyssey-config "$ODYSSEY_CONFIG" \
  -postgres-config "$CI_DIR/pgdata/postgresql.conf" \
  -artifacts-dir "$CI_DIR/artifacts"
```

For a single-VM setup, use `-agents 127.0.0.1:9000`. With two agents and
`-clients 4`, the example runs eight clients in total.

### Worker options

| Flag | Default | Description |
|------|---------|-------------|
| `-agents` | — | Comma-separated list of one or more distinct gRPC addresses in `host:port` form. Required for a distributed run. |
| `-host`, `-port` | `127.0.0.1`, `6432` | Odyssey endpoint reachable from the worker and generators. The worker's SQL check uses `sslmode=disable`. |
| `-db`, `-user` | — | Client-facing database and user in the Odyssey route. Required with `-agents`. |
| `-clients` | `1` | Number of clients per generator, from 1 to 10000. |
| `-duration`, `-progress` | `1`, `1` | Run duration and progress interval in seconds. Duration is 1 to 86400 and the interval must be between 1 and the duration. Use an interval that divides the duration. |
| `-commit-hash`, `-stand` | — | Required commit hash and stand identifier. Reuse the identifier when comparing runs on the same setup. |
| `-odyssey-config`, `-postgres-config` | — | Required paths to configuration snapshots on the worker host. |
| `-database-url` | `RESULTS_DATABASE_URL` | Required direct connection URI for the results database. |
| `-artifacts-dir` | `./benchmark-artifacts` | Directory for raw logs, relative to the working directory when given as a relative path. |
| `-scenario` | `pgbench` | Benchmark scenario. Only `pgbench` is supported. |
| `-poll` | `200ms` | Interval between gRPC status checks. |
| `-input`, `-started-at` | — | Saved `pgbench` output and measurement start time in RFC3339Nano format. Use these options in file import mode. |

To import a manual run, capture stdout and stderr together so the file includes
the final summary and the `progress:` lines. Pass the file and start time with
`-input` and `-started-at`, omit `-agents`, and supply the actual workload
parameters, commit hash, stand, and configuration snapshots.

## Inspect benchmark results

The worker prints `saved benchmark run <UUID> on <agent>` for each successful
generator run. It writes `stdout.log` and `stderr.log` to
`<artifacts-dir>/<run_group_id>/<run_id>/`. In PostgreSQL, `benchmark_runs`
contains one row per generator, `benchmark_samples` holds per-interval
metrics, and `benchmark_groups` summarizes each group.

```sh
psql "$RESULTS_DATABASE_URL" -X -c '
  SELECT run_group_id, commit_hash, generators, succeeded, valid, tps, latency_avg_ms
  FROM benchmark_groups ORDER BY created_at DESC LIMIT 10'
psql "$RESULTS_DATABASE_URL" -X -c '
  SELECT run_group_id, agent_address, status, error_message
  FROM benchmark_runs ORDER BY created_at DESC LIMIT 10'
```

A complete, successful group has `valid = true`. An unreachable generator or
missing `pgbench` tables cause the worker to exit before it creates any run
rows. For failures during a run, check `error_message` and the raw logs. If a
result write fails, the raw logs already written to the artifacts directory
stay there. Running the worker again creates a new group.

## Run on GitHub Actions

The `CI benchmarks` workflow runs on pushes to `master`. It benchmarks each
new commit on the branch's first-parent history in order. If the previous
branch tip is unavailable, the job benchmarks the pushed tip.

1. Register one Linux self-hosted runner with the `odyssey-benchmark` label
   on the VM that runs Odyssey. A single runner keeps jobs on the same
   benchmark stand from overlapping.
2. Install the build prerequisites, `timeout`, and the PostgreSQL client tools
   `psql` and `pg_isready` on that VM. Start the load generators and prepare
   the workload and results databases.
3. Copy `benchmarks/bench.conf.example` to
   `$HOME/.config/odyssey/bench.conf` for the runner account, or set the
   repository Actions variable `ODYSSEY_BENCH_CONFIG` to an absolute path
   to the configuration file on the runner. Set the generator addresses,
   `ODYSSEY_HOST`, and `RESULTS_DATABASE_URL` for the stand.
4. Point `ODYSSEY_CONFIG` to an absolute path on the VM. Use `daemonize no`,
   `enable_online_restart no`, `bindwith_reuseport no`, and the
   `benchmark/benchmark` route on port `6432`. Leave this endpoint free so
   the job can start each test instance.

For each commit, the job builds and starts Odyssey, waits for a successful
SQL query, and invokes `sh bench.sh ci` for six runs. It sets
`ODYSSEY_COMMIT` from the tested revision. The worker stores metrics in
PostgreSQL and the workflow uploads the tested hashes and group IDs. A failed
benchmark makes the job fail after it has attempted the other commits.

## Compare a baseline and candidate

Keep the PostgreSQL scale, generator hosts, and workload settings consistent
across the two series. Run the scripts from the `benchmarks/` directory.

1. Run `sh build.sh` to build the worker and the comparison tool.
2. Copy `bench.conf.example` to `../bench.conf` and set the addresses,
   configuration path, and results database URI. The scripts use the
   `benchmark` database and user on port `6432`.
3. Start the baseline Odyssey version, set its hash in `ODYSSEY_COMMIT` in
   `bench.conf`, and run `sh bench.sh baseline`. Start the candidate version,
   update the hash, and run `sh bench.sh candidate`. Each series runs six
   benchmarks and records their group IDs.
4. Run `sh compare.sh` to print the comparison and save it to the results
   database.

`bench.sh` uses `WORKLOAD_DATABASE_URL` to read `pg_settings` when set.
Set it when the workload and results databases use different PostgreSQL
instances. By default the script uses `RESULTS_DATABASE_URL`. If the running
Odyssey configuration contains secrets, set `ODYSSEY_CONFIG_SNAPSHOT` to a
redacted copy for the results database.

Set `PROGRESS` in `bench.conf` to change the progress interval in seconds.
It defaults to 5 seconds, or 1 second for runs shorter than 5 seconds.
Choose an interval that divides `DURATION` so `pgbench` reports progress
through the end of the run. Configure credentials in `.pgpass` or the
connection settings so the PostgreSQL client can connect without prompting.
