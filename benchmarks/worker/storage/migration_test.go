package storage

import (
	"context"
	"os"
	"strings"
	"testing"
	"time"

	"github.com/google/uuid"
	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgxpool"
)

func TestSummaryMigrationPreservesLegacyData(t *testing.T) {
	databaseURL := os.Getenv("RESULTS_TEST_DATABASE_URL")
	if databaseURL == "" {
		t.Skip("RESULTS_TEST_DATABASE_URL is not set")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	admin, err := New(ctx, databaseURL)
	if err != nil {
		t.Fatal(err)
	}
	defer admin.Close()
	schemaName := "summary_migration_" + strings.ReplaceAll(uuid.NewString(), "-", "")
	quotedSchema := pgx.Identifier{schemaName}.Sanitize()
	if _, err := admin.pool.Exec(ctx, "CREATE SCHEMA "+quotedSchema); err != nil {
		t.Fatal(err)
	}
	defer func() {
		cleanupCtx, cleanupCancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cleanupCancel()
		if _, err := admin.pool.Exec(cleanupCtx, "DROP SCHEMA "+quotedSchema+" CASCADE"); err != nil {
			t.Errorf("drop isolated schema: %v", err)
		}
	}()
	config, err := pgxpool.ParseConfig(databaseURL)
	if err != nil {
		t.Fatal(err)
	}
	config.ConnConfig.RuntimeParams["search_path"] = schemaName
	pool, err := pgxpool.NewWithConfig(ctx, config)
	if err != nil {
		t.Fatal(err)
	}
	defer pool.Close()
	repository := &PostgresRepository{pool: pool}
	const legacyDDL = `CREATE TABLE IF NOT EXISTS benchmark_runs (
    id UUID PRIMARY KEY,
    commit_hash TEXT,
    scenario TEXT NOT NULL,
    status TEXT NOT NULL,
    pgbench_version TEXT,
    pgbench_args JSONB NOT NULL DEFAULT '{}'::jsonb,
    config JSONB NOT NULL DEFAULT '{}'::jsonb,
    environment JSONB,
    started_at TIMESTAMPTZ,
    finished_at TIMESTAMPTZ,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    error_message TEXT,
    total_transactions BIGINT,
    environment_id TEXT,
    odyssey_config TEXT,
    odyssey_config_sha256 TEXT,
    postgres_config TEXT,
    postgres_config_sha256 TEXT,
    run_group_id UUID,
    agent_address TEXT
);

CREATE TABLE IF NOT EXISTS benchmark_samples (
    run_id UUID NOT NULL REFERENCES benchmark_runs(id) ON DELETE CASCADE,
    interval_start TIMESTAMPTZ NOT NULL,
    interval_seconds DOUBLE PRECISION NOT NULL CHECK (interval_seconds > 0),
    num_transactions BIGINT NOT NULL CHECK (num_transactions >= 0),
    failed_transactions BIGINT NOT NULL DEFAULT 0,
    latency_sum_us BIGINT NOT NULL CHECK (latency_sum_us >= 0),
    latency_sum_sq_us2 BIGINT NOT NULL CHECK (latency_sum_sq_us2 >= 0),
    latency_min_us BIGINT CHECK (latency_min_us >= 0),
    latency_max_us BIGINT CHECK (latency_max_us >= 0),
    tps DOUBLE PRECISION NOT NULL CHECK (tps >= 0),
    latency_avg_ms DOUBLE PRECISION,
    latency_stddev_ms DOUBLE PRECISION,
    PRIMARY KEY (run_id, interval_start)
);`
	if _, err := pool.Exec(ctx, legacyDDL); err != nil {
		t.Fatal(err)
	}

	runID, groupID := uuid.New(), uuid.New()
	started := time.Now().UTC().Truncate(time.Microsecond)
	if _, err := pool.Exec(ctx, `INSERT INTO benchmark_runs
	 (id, scenario, status, total_transactions, run_group_id, commit_hash, config, started_at, environment_id)
	 VALUES ($1, 'pgbench', 'succeeded', 123, $2, 'legacy', '{"clients":2}', $3, 'main')`, runID, groupID, started); err != nil {
		t.Fatal(err)
	}
	if _, err := pool.Exec(ctx, `INSERT INTO benchmark_samples
	 (run_id, interval_start, interval_seconds, num_transactions, failed_transactions,
	 latency_sum_us, latency_sum_sq_us2, tps, latency_avg_ms)
	 VALUES ($1, $2, 3, 120, 0, 120000, 120000000, 40, 1)`, runID, started); err != nil {
		t.Fatal(err)
	}
	if _, err := pool.Exec(ctx, `CREATE VIEW benchmark_groups AS
SELECT run_group_id, min(environment_id) AS environment_id, min(commit_hash) AS commit_hash,
min(created_at) AS created_at, count(*) AS generators, count(*) AS succeeded,
true AS valid, sum(total_transactions) AS total_transactions,
NULL::float8 AS tps, NULL::float8 AS latency_avg_ms, 0::numeric AS failed_transactions
FROM benchmark_runs GROUP BY run_group_id`); err != nil {
		t.Fatal(err)
	}
	var originalRun, originalSample string
	if err := pool.QueryRow(ctx, `SELECT ((to_jsonb(r) - 'environment_id' - 'environment') || jsonb_build_object('stand_id', r.environment_id, 'stand', r.environment))::text, to_jsonb(s)::text
	 FROM benchmark_runs r JOIN benchmark_samples s ON s.run_id = r.id
	 WHERE r.id = $1`, runID).Scan(&originalRun, &originalSample); err != nil {
		t.Fatal(err)
	}
	columns := []string{"endpoint", "summary_failed_transactions", "summary_duration_seconds", "summary_duration_source",
		"summary_tps", "summary_tps_definition", "summary_latency_avg_ms", "expected_generators"}
	if err := repository.EnsureSchema(ctx); err != nil {
		t.Fatal(err)
	}

	if err := repository.EnsureSchema(ctx); err != nil {
		t.Fatal(err)
	}
	var gotRun, gotSample string
	var summaryNull, legacyInvalid bool
	if err := pool.QueryRow(ctx, `SELECT (to_jsonb(r) - $2::text[])::text,
	 to_jsonb(s)::text, NOT g.valid AND g.total_transactions IS NULL
		 AND g.tps IS NULL AND g.latency_avg_ms IS NULL AND g.failed_transactions IS NULL,
	 r.summary_failed_transactions IS NULL AND r.summary_duration_seconds IS NULL
	 AND r.summary_duration_source IS NULL AND r.summary_tps IS NULL
	 AND r.summary_tps_definition IS NULL AND r.summary_latency_avg_ms IS NULL
			 AND r.expected_generators IS NULL
	 FROM benchmark_runs r JOIN benchmark_samples s ON s.run_id = r.id
	 JOIN benchmark_groups g ON g.run_group_id = r.run_group_id WHERE r.id = $1`, runID, columns).Scan(
		&gotRun, &gotSample, &legacyInvalid, &summaryNull); err != nil {
		t.Fatal(err)
	}
	if gotRun != originalRun || gotSample != originalSample || !legacyInvalid || !summaryNull {
		t.Fatalf("migration changed legacy data: run=%s sample=%s legacyInvalid=%v summaryNull=%v", gotRun, gotSample, legacyInvalid, summaryNull)
	}
}
