package storage

import (
	"context"
	"os"
	"testing"
	"time"

	"github.com/google/uuid"
	"github.com/yandex/odyssey/benchmarks/worker/models"
)

func resultRepository(t *testing.T) (*PostgresRepository, context.Context) {
	t.Helper()
	url := os.Getenv("RESULTS_TEST_DATABASE_URL")
	if url == "" {
		t.Skip("RESULTS_TEST_DATABASE_URL is not set")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	t.Cleanup(cancel)
	r, err := New(ctx, url)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(r.Close)
	if err := r.EnsureSchema(ctx); err != nil {
		t.Fatal(err)
	}
	return r, ctx
}

func completeResult(start time.Time, total int64, tps, latency float64) models.BenchmarkRunResult {
	failures, duration := int64(0), 10.0
	return models.BenchmarkRunResult{
		Version: "pgbench 18", StartedAt: &start, FinishedAt: start.Add(10 * time.Second), TotalTransactions: &total,
		Summary: models.PgbenchSummary{
			FailedTransactions: &failures, DurationSeconds: &duration, DurationSource: "actual",
			TPS: &tps, TPSDefinition: "without initial connection time", LatencyAvgMS: &latency,
		},
		Samples: []models.BenchmarkSample{{IntervalStart: start, IntervalSeconds: 1, NumTransactions: 7, TPS: 7}},
	}
}

func TestSaveResultAtomic(t *testing.T) {
	r, ctx := resultRepository(t)
	start := time.Now().UTC().Truncate(time.Microsecond)
	ids, err := r.CreateRuns(ctx, models.BenchmarkRun{RunGroupID: uuid.New(), Scenario: "pgbench", Status: "running"}, []string{"agent"})
	if err != nil {
		t.Fatal(err)
	}
	id := ids[0]
	t.Cleanup(func() { _, _ = r.pool.Exec(context.Background(), "DELETE FROM benchmark_runs WHERE id = $1", id) })
	original := completeResult(start, 100, 10, 2)
	if err := r.SaveResult(ctx, id, original); err != nil {
		t.Fatal(err)
	}
	snapshot := func() string {
		t.Helper()
		var value string
		if err := r.pool.QueryRow(ctx, `SELECT jsonb_build_array(to_jsonb(r),
		 (SELECT jsonb_agg(s ORDER BY interval_start) FROM benchmark_samples s WHERE run_id = r.id))::text
		 FROM benchmark_runs r WHERE id = $1`, id).Scan(&value); err != nil {
			t.Fatal(err)
		}
		return value
	}
	before := snapshot()
	bad := completeResult(start.Add(time.Hour), 200, 20, 4)
	message := "failed"
	bad.ErrorMessage = &message
	bad.Version = "different"
	bad.Samples = append(bad.Samples, models.BenchmarkSample{IntervalStart: start, IntervalSeconds: -1})
	if err := r.SaveResult(ctx, id, bad); err == nil {
		t.Fatal("bad sample accepted")
	}
	if after := snapshot(); after != before {
		t.Fatalf("failed result changed database: before=%s after=%s", before, after)
	}
}

func TestCreateRunsAndGroupMetrics(t *testing.T) {
	r, ctx := resultRepository(t)
	start := time.Now().UTC().Truncate(time.Microsecond)
	run := models.BenchmarkRun{RunGroupID: uuid.New(), Scenario: "pgbench", Status: "running"}
	t.Cleanup(func() {
		_, _ = r.pool.Exec(context.Background(), "DELETE FROM benchmark_runs WHERE run_group_id = $1", run.RunGroupID)
	})
	ids, err := r.CreateRuns(ctx, run, []string{"a", "b"})
	if err != nil {
		t.Fatal(err)
	}
	assertGroup := func(wantValid bool) {
		t.Helper()
		var valid bool
		var total, tps, latency, failures *float64
		if err := r.pool.QueryRow(ctx, `SELECT valid, total_transactions::float8, tps::float8,
		 latency_avg_ms, failed_transactions::float8 FROM benchmark_groups WHERE run_group_id = $1`, run.RunGroupID).Scan(&valid, &total, &tps, &latency, &failures); err != nil {
			t.Fatal(err)
		}
		if valid != wantValid {
			t.Fatalf("valid = %v, want %v", valid, wantValid)
		}
		if !valid {
			if total != nil || tps != nil || latency != nil || failures != nil {
				t.Fatal("invalid group exposes metrics")
			}
		} else if total == nil || *total != 400 || tps == nil || *tps != 40 || latency == nil || *latency != 3.5 || failures == nil || *failures != 0 {
			t.Fatalf("unexpected metrics: %v %v %v %v", total, tps, latency, failures)
		}
	}
	assertGroup(false)
	if err := r.SaveResult(ctx, ids[0], completeResult(start, 100, 10, 2)); err != nil {
		t.Fatal(err)
	}
	assertGroup(false)
	if err := r.SaveResult(ctx, ids[1], completeResult(start, 300, 30, 4)); err != nil {
		t.Fatal(err)
	}
	assertGroup(true)
	if _, err := r.pool.Exec(ctx, "DELETE FROM benchmark_runs WHERE id = $1", ids[1]); err != nil {
		t.Fatal(err)
	}
	assertGroup(false)
}
