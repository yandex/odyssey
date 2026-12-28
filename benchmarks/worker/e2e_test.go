package main

import (
	"context"
	"crypto/sha256"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/jackc/pgx/v5"
	"github.com/yandex/odyssey/benchmarks/worker/storage"
)

func TestWorkerE2E(t *testing.T) {
	odyssey := os.Getenv("ODYSSEY_BIN")
	if odyssey == "" {
		t.Skip("set ODYSSEY_BIN to run the end-to-end test")
	}
	if os.Geteuid() == 0 {
		t.Fatal("initdb requires a non-root user")
	}
	pgBin := os.Getenv("PG_BIN")
	if pgBin == "" {
		output, err := exec.Command("pg_config", "--bindir").Output()
		if err != nil {
			t.Fatal("set PG_BIN or install pg_config")
		}
		pgBin = strings.TrimSpace(string(output))
	}
	dir := t.TempDir()
	env := []string{}
	for _, entry := range os.Environ() {
		key, _, _ := strings.Cut(entry, "=")
		if !strings.HasPrefix(key, "PG") && !strings.HasPrefix(key, "LC_") && key != "LANG" && key != "PATH" {
			env = append(env, entry)
		}
	}
	env = append(env, "PATH="+pgBin+string(os.PathListSeparator)+os.Getenv("PATH"), "LC_ALL=C")
	run := func(binary string, args ...string) {
		t.Helper()
		output, err := runCommand(env, binary, args...)
		if err != nil {
			t.Fatalf("%s: %v\n%s", binary, err, output)
		}
	}
	write := func(path, text string) {
		t.Helper()
		if err := os.WriteFile(path, []byte(text), 0600); err != nil {
			t.Fatal(err)
		}
	}
	worker := filepath.Join(dir, "worker")
	server := filepath.Join(dir, "server")
	run("go", "build", "-o", worker, ".")
	run("go", "build", "-o", server, "./cmd/load-generator-server")

	pgPort := freePort(t)
	data := filepath.Join(dir, "data")
	run(filepath.Join(pgBin, "initdb"), "-D", data, "-U", "postgres", "--auth=trust", "--no-locale", "--encoding=UTF8")
	pgConfig := fmt.Sprintf("listen_addresses = '127.0.0.1'\nport = %d\nunix_socket_directories = ''\nshared_buffers = '16MB'\n", pgPort)
	pgPath := filepath.Join(data, "postgresql.conf")
	write(pgPath, pgConfig)
	startProcess(t, env, filepath.Join(dir, "postgres.log"), filepath.Join(pgBin, "postgres"), "-D", data)

	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()
	url := func(database string) string {
		return fmt.Sprintf("postgres://postgres@127.0.0.1:%d/%s?sslmode=disable&connect_timeout=2", pgPort, database)
	}
	var db *pgx.Conn
	waitReady(t, func(ctx context.Context) error {
		var err error
		db, err = pgx.Connect(ctx, url("postgres"))
		return err
	})
	defer closeDB(db)
	for _, name := range []string{"backend", "empty_backend", "results"} {
		if _, err := db.Exec(ctx, "CREATE DATABASE "+name); err != nil {
			t.Fatal(err)
		}
	}
	results, err := pgx.Connect(ctx, url("results"))
	if err != nil {
		t.Fatal(err)
	}
	defer closeDB(results)
	schemaRepo, err := storage.New(ctx, url("results"))
	if err != nil {
		t.Fatal(err)
	}
	if err := schemaRepo.EnsureSchema(ctx); err != nil {
		t.Fatal(err)
	}
	schemaRepo.Close()
	artifactsDir := t.TempDir()
	run(filepath.Join(pgBin, "pgbench"), "-i", "-s", "1", "-h", "127.0.0.1", "-p", strconv.Itoa(pgPort), "-U", "postgres", "backend")
	var exists bool
	if err := db.QueryRow(ctx, "SELECT EXISTS (SELECT FROM pg_database WHERE datname = 'workload')").Scan(&exists); err != nil || exists {
		t.Fatalf("workload must exist only as an Odyssey alias: exists=%v, error=%v", exists, err)
	}

	odysseyPort := freePort(t)
	odysseyConfig := fmt.Sprintf(`daemonize no
log_to_stdout yes
log_format "%%p %%t %%l %%m\n"
workers 1
resolvers 1
locks_dir %q
listen {
 host "127.0.0.1"
 port %d
}
storage "backend" {
 type "remote"
 host "127.0.0.1"
 port %d
}
`, dir, odysseyPort, pgPort)
	for _, route := range []struct{ alias, database string }{{"workload", "backend"}, {"unprepared", "empty_backend"}} {
		odysseyConfig += fmt.Sprintf(`database %q {
 user "postgres" {
  authentication "none"
  storage "backend"
  storage_db %q
  storage_user "postgres"
  pool "transaction"
  pool_size 4
 }
}
`, route.alias, route.database)
	}
	odysseyPath := filepath.Join(dir, "odyssey.conf")
	write(odysseyPath, odysseyConfig)
	startProcess(t, env, filepath.Join(dir, "odyssey.log"), odyssey, odysseyPath)
	waitReady(t, func(ctx context.Context) error {
		conn, err := pgx.Connect(ctx, fmt.Sprintf("postgres://postgres@127.0.0.1:%d/workload?sslmode=disable", odysseyPort))
		if err != nil {
			return err
		}
		defer closeDB(conn)
		return conn.Ping(ctx)
	})
	const genCount = 3
	var addresses []string
	for i := range genCount {
		address := net.JoinHostPort("127.0.0.1", strconv.Itoa(freePort(t)))
		addresses = append(addresses, address)
		startProcess(t, env, filepath.Join(dir, fmt.Sprintf("server%d.log", i)), server, "-address", address)
		waitReady(t, func(ctx context.Context) error {
			conn, err := (&net.Dialer{}).DialContext(ctx, "tcp", address)
			if err == nil {
				conn.Close()
			}
			return err
		})
	}
	agents := strings.Join(addresses, ",")
	workerArgs := func(database, stand string, extra ...string) []string {
		return append([]string{
			"-database-url", url("results"), "-agents", agents,
			"-host", "127.0.0.1", "-port", strconv.Itoa(odysseyPort),
			"-db", database, "-user", "postgres", "-clients", "1", "-duration", "3", "-progress", "1",
			"-commit-hash", "e2e", "-stand", stand,
			"-odyssey-config", odysseyPath, "-postgres-config", pgPath,
			"-artifacts-dir", artifactsDir,
		}, extra...)
	}
	countRuns := func(t *testing.T, stand string) int64 {
		t.Helper()
		var runs int64
		if err := results.QueryRow(ctx, "SELECT count(*) FROM benchmark_runs WHERE stand_id = $1", stand).Scan(&runs); err != nil {
			t.Fatal(err)
		}
		return runs
	}

	t.Run("unprepared database is rejected before runs are created", func(t *testing.T) {
		output, err := runCommand(env, worker, workerArgs("unprepared", "unprepared")...)
		if err == nil || !strings.Contains(output, "not initialized by pgbench") || countRuns(t, "unprepared") != 0 {
			t.Fatalf("err=%v runs=%d\n%s", err, countRuns(t, "unprepared"), output)
		}
	})
	t.Run("unavailable generator is rejected before runs are created", func(t *testing.T) {
		dead := net.JoinHostPort("127.0.0.1", strconv.Itoa(freePort(t)))
		args := workerArgs("workload", "unavailable")
		args[3] = agents + "," + dead
		output, err := runCommand(env, worker, args...)
		if err == nil || !strings.Contains(output, "is unavailable") || countRuns(t, "unavailable") != 0 {
			t.Fatalf("err=%v runs=%d\n%s", err, countRuns(t, "unavailable"), output)
		}
	})
	t.Run("sigterm stops generators", func(t *testing.T) {
		cmd := exec.Command(worker, workerArgs("workload", "sigterm", "-duration", "30")...)
		cmd.Env = env
		var output strings.Builder
		cmd.Stdout, cmd.Stderr = &output, &output
		if err := cmd.Start(); err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { cmd.Process.Kill() })
		waitReady(t, func(ctx context.Context) error {
			var busy int
			if err := db.QueryRow(ctx, "SELECT count(*) FROM pg_stat_activity WHERE application_name = 'pgbench'").Scan(&busy); err != nil {
				return err
			}
			if busy < genCount {
				return fmt.Errorf("%d pgbench connections active", busy)
			}
			return nil
		})
		if err := cmd.Process.Signal(syscall.SIGTERM); err != nil {
			t.Fatal(err)
		}
		done := make(chan error, 1)
		go func() { done <- cmd.Wait() }()
		select {
		case err := <-done:
			if err == nil {
				t.Fatalf("worker must exit with error after SIGTERM\n%s", output.String())
			}
		case <-time.After(15 * time.Second):
			cmd.Process.Kill()
			t.Fatalf("worker did not exit after SIGTERM\n%s", output.String())
		}
		var statuses []string
		if err := results.QueryRow(ctx, "SELECT array_agg(DISTINCT status) FROM benchmark_runs WHERE stand_id = 'sigterm'").Scan(&statuses); err != nil {
			t.Fatal(err)
		}
		if len(statuses) != 1 || statuses[0] != "failed" || countRuns(t, "sigterm") != genCount {
			t.Fatalf("statuses after SIGTERM: %v\n%s", statuses, output.String())
		}
		waitReady(t, func(ctx context.Context) error {
			var busy int
			if err := db.QueryRow(ctx, "SELECT count(*) FROM pg_stat_activity WHERE application_name = 'pgbench'").Scan(&busy); err != nil {
				return err
			}
			if busy != 0 {
				return fmt.Errorf("%d pgbench connections still active", busy)
			}
			return nil
		})
	})

	var before int64
	backend, err := pgx.Connect(ctx, url("backend"))
	if err != nil {
		t.Fatal(err)
	}
	defer closeDB(backend)
	if err := backend.QueryRow(ctx, "SELECT count(*) FROM pgbench_history").Scan(&before); err != nil {
		t.Fatal(err)
	}
	output, err := runCommand(env, worker, workerArgs("workload", "success")...)
	if err != nil {
		t.Fatalf("worker: %v\n%s", err, output)
	}
	var runs, groups, agentCount int64
	var statuses []string
	var total *int64
	var valid bool
	err = results.QueryRow(ctx, `SELECT count(*), count(DISTINCT run_group_id), count(DISTINCT agent_address),
 array_agg(DISTINCT status), sum(total_transactions),
 bool_and(commit_hash = 'e2e' AND odyssey_config = $2 AND odyssey_config_sha256 = $3
 AND postgres_config = $4 AND postgres_config_sha256 = $5
 AND finished_at >= started_at AND pgbench_args->>'db' = 'workload'
  AND summary_failed_transactions = 0 AND summary_duration_seconds = 3
  AND summary_duration_source = 'requested' AND summary_tps > 0
  AND summary_tps_definition = 'without initial connection time' AND summary_latency_avg_ms >= 0)
 FROM benchmark_runs WHERE stand_id = $1`,
		"success", odysseyConfig, fmt.Sprintf("%x", sha256.Sum256([]byte(odysseyConfig))),
		pgConfig, fmt.Sprintf("%x", sha256.Sum256([]byte(pgConfig)))).Scan(
		&runs, &groups, &agentCount, &statuses, &total, &valid)
	if err != nil {
		t.Fatal(err)
	}
	if runs != genCount || groups != 1 || agentCount != genCount || len(statuses) != 1 || statuses[0] != "succeeded" || !valid {
		t.Fatalf("invalid runs: count=%d groups=%d agents=%d statuses=%v valid=%v", runs, groups, agentCount, statuses, valid)
	}
	var samples, failed, versions, errors int64
	if err := results.QueryRow(ctx, `SELECT count(s.run_id), COALESCE(sum(s.failed_transactions), 0),
 count(DISTINCT r.pgbench_version), count(r.error_message)
 FROM benchmark_runs r LEFT JOIN benchmark_samples s ON s.run_id = r.id
 WHERE r.stand_id = 'success'`).Scan(&samples, &failed, &versions, &errors); err != nil {
		t.Fatal(err)
	}
	if versions != 1 || total == nil || *total <= 0 || errors != 0 || samples < genCount || failed != 0 {
		t.Fatalf("invalid result: versions=%d total=%v errors=%d samples=%d failed=%d", versions, total, errors, samples, failed)
	}
	var transactions int64
	if err := backend.QueryRow(ctx, "SELECT count(*) FROM pgbench_history").Scan(&transactions); err != nil {
		t.Fatal(err)
	}
	if transactions-before != *total {
		t.Fatalf("backend transactions=%d, saved total=%d", transactions-before, *total)
	}
	var groupValid bool
	if err := results.QueryRow(ctx, `SELECT g.valid AND g.generators = $1 AND g.succeeded = $1
 AND g.total_transactions = r.total AND g.failed_transactions = 0
 AND abs(g.tps - r.tps) < 1e-9 AND abs(g.latency_avg_ms - r.latency) < 1e-9
 AND r.expected_count
 FROM benchmark_groups g JOIN (
 SELECT run_group_id, sum(total_transactions) AS total, sum(summary_tps) AS tps,
 sum(summary_latency_avg_ms * total_transactions) / sum(total_transactions)::float8 AS latency,
 bool_and(expected_generators = $1) AS expected_count
 FROM benchmark_runs WHERE stand_id = 'success' GROUP BY run_group_id
 ) r USING (run_group_id)`, genCount).Scan(&groupValid); err != nil || !groupValid {
		t.Fatalf("success summary/view valid=%v error=%v", groupValid, err)
	}
	rows, err := results.Query(ctx, "SELECT run_group_id::text, id::text FROM benchmark_runs WHERE stand_id = 'success'")
	if err != nil {
		t.Fatal(err)
	}
	defer rows.Close()
	for rows.Next() {
		var group, id string
		if err := rows.Scan(&group, &id); err != nil {
			t.Fatal(err)
		}
		for _, name := range []string{"stdout.log", "stderr.log"} {
			data, err := os.ReadFile(filepath.Join(artifactsDir, group, id, name))
			if err != nil {
				t.Fatal(err)
			}
			if name == "stdout.log" && !strings.Contains(string(data), "number of transactions actually processed:") {
				t.Fatalf("missing raw summary: %s", data)
			}
		}
	}
	if err := rows.Err(); err != nil {
		t.Fatal(err)
	}
}

func runCommand(env []string, binary string, args ...string) (string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Minute)
	defer cancel()
	cmd := exec.CommandContext(ctx, binary, args...)
	cmd.Env = env
	cmd.WaitDelay = 2 * time.Second
	output, err := cmd.CombinedOutput()
	return string(output), err
}

func startProcess(t *testing.T, env []string, path, binary string, args ...string) {
	t.Helper()
	log, err := os.Create(path)
	if err != nil {
		t.Fatal(err)
	}
	cmd := exec.Command(binary, args...)
	cmd.Env = env
	cmd.Stdout, cmd.Stderr = log, log
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	if err := cmd.Start(); err != nil {
		log.Close()
		t.Fatal(err)
	}
	done := make(chan struct{})
	go func() { cmd.Wait(); close(done) }()
	t.Cleanup(func() {
		defer log.Close()
		syscall.Kill(-cmd.Process.Pid, syscall.SIGTERM)
		select {
		case <-done:
		case <-time.After(3 * time.Second):
		}
		syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL)
		select {
		case <-done:
		case <-time.After(3 * time.Second):
			t.Errorf("%s did not stop", binary)
		}
		if t.Failed() {
			text, _ := os.ReadFile(path)
			t.Logf("%s:\n%s", binary, text)
		}
	})
}

func freePort(t *testing.T) int {
	t.Helper()
	conn, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	return conn.Addr().(*net.TCPAddr).Port
}

func waitReady(t *testing.T, check func(context.Context) error) {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	var err error
	for time.Now().Before(deadline) {
		ctx, cancel := context.WithTimeout(context.Background(), 500*time.Millisecond)
		err = check(ctx)
		cancel()
		if err == nil {
			return
		}
		time.Sleep(50 * time.Millisecond)
	}
	t.Fatalf("server not ready: %v", err)
}

func closeDB(conn *pgx.Conn) {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	conn.Close(ctx)
}
