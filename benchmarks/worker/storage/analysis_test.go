package storage

import (
	"context"
	"encoding/json"
	"reflect"
	"testing"
	"time"

	"github.com/google/uuid"
	"github.com/yandex/odyssey/benchmarks/worker/analysis"
	"github.com/yandex/odyssey/benchmarks/worker/models"
)

func createAnalysisGroup(t *testing.T, r *PostgresRepository, ctx context.Context, commit string, tps float64) (uuid.UUID, []uuid.UUID) {
	t.Helper()
	id := uuid.New()
	run := models.BenchmarkRun{
		RunGroupID: id, CommitHash: &commit, Scenario: "pgbench", Status: "running",
		StandID: "test-stand", OdysseyConfigHash: "odyssey-snapshot", PostgresConfigHash: "postgres-snapshot",
		PgbenchArgs: map[string]any{"clients": 4, "duration": 10, "progress": 1, "host": "pooler", "port": 6432,
			"db": "bench", "user": "bench", "protocol": "simple", "workload": "tpcb-like", "warmup_seconds": 0},
	}
	t.Cleanup(func() {
		_, _ = r.pool.Exec(context.Background(), "DELETE FROM benchmark_runs WHERE run_group_id = $1", id)
	})
	ids, err := r.CreateRuns(ctx, run, []string{"agent-b", "agent-a"})
	if err != nil {
		t.Fatal(err)
	}
	for i, runID := range ids {
		result := completeResult(time.Now().UTC(), int64(100*(i+1)), tps*float64(i+1), float64(2*(i+1)))
		result.Samples = nil
		duration := 9.9 + float64(i)*0.2
		result.Summary.DurationSeconds = &duration
		if err := r.SaveResult(ctx, runID, result); err != nil {
			t.Fatal(err)
		}
	}
	return id, ids
}

func TestAnalysisComparisonSnapshot(t *testing.T) {
	r, ctx := resultRepository(t)
	var baselineIDs, candidateIDs []uuid.UUID
	for i := 0; i < 3; i++ {
		baseline, _ := createAnalysisGroup(t, r, ctx, "baseline", 100+float64(i))
		candidate, _ := createAnalysisGroup(t, r, ctx, "candidate", 110+float64(i))
		baselineIDs = append(baselineIDs, baseline)
		candidateIDs = append(candidateIDs, candidate)
	}
	baseline, err := r.LoadAnalysisGroups(ctx, baselineIDs)
	if err != nil {
		t.Fatal(err)
	}
	candidate, err := r.LoadAnalysisGroups(ctx, candidateIDs)
	if err != nil {
		t.Fatal(err)
	}
	for i, group := range baseline {
		if group.ID != baselineIDs[i] || !group.Valid || group.Commit != "baseline" || group.TPS != 3*(100+float64(i)) || group.LatencyMS != 10.0/3 {
			t.Fatalf("unexpected group: %+v", group)
		}
	}
	report, err := analysis.Compare(baseline, candidate, baseline, 5)
	if err != nil {
		t.Fatal(err)
	}
	if report.Verdict != "no_regression" || baseline[0].Profile != candidate[0].Profile {
		t.Fatalf("unexpected report: %+v", report)
	}
	id, err := r.SaveComparison(ctx, report)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		_, _ = r.pool.Exec(context.Background(), "DELETE FROM benchmark_comparisons WHERE id = $1", id)
	})
	if _, err := r.pool.Exec(ctx, "UPDATE benchmark_runs SET commit_hash = 'changed' WHERE run_group_id = $1", baselineIDs[0]); err != nil {
		t.Fatal(err)
	}
	var data []byte
	var created time.Time
	if err := r.pool.QueryRow(ctx, "SELECT report, created_at FROM benchmark_comparisons WHERE id = $1", id).Scan(&data, &created); err != nil {
		t.Fatal(err)
	}
	var stored analysis.Report
	if err := json.Unmarshal(data, &stored); err != nil {
		t.Fatal(err)
	}
	if id == uuid.Nil || created.IsZero() || !reflect.DeepEqual(stored, report) {
		t.Fatalf("report snapshot changed: %+v", stored)
	}
}

func TestAnalysisRejectsDifferentProfiles(t *testing.T) {
	r, ctx := resultRepository(t)
	baselineID, _ := createAnalysisGroup(t, r, ctx, "baseline", 100)
	candidateID, _ := createAnalysisGroup(t, r, ctx, "candidate", 110)
	if _, err := r.pool.Exec(ctx, "UPDATE benchmark_runs SET stand_id = 'other' WHERE run_group_id = $1", candidateID); err != nil {
		t.Fatal(err)
	}
	groups, err := r.LoadAnalysisGroups(ctx, []uuid.UUID{baselineID, candidateID})
	if err != nil {
		t.Fatal(err)
	}
	report, err := analysis.Compare(groups[:1], groups[1:], groups[:1], 5)
	if err != nil || report.Verdict != "invalid_experiment" {
		t.Fatalf("incompatible groups: report=%+v err=%v", report, err)
	}
}
