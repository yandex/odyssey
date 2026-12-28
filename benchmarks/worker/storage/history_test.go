package storage

import (
	"testing"
	"time"

	"github.com/google/uuid"
)

func TestLoadHistory(t *testing.T) {
	r, ctx := resultRepository(t)
	start := time.Now().UTC()
	stand := uuid.NewString()
	create := func(offset time.Duration) uuid.UUID {
		t.Helper()
		id, _ := createAnalysisGroup(t, r, ctx, "commit", 100)
		_, err := r.pool.Exec(ctx, `UPDATE benchmark_runs SET created_at=$2, stand_id=$3 WHERE run_group_id=$1`, id, start.Add(offset), stand)
		if err != nil {
			t.Fatal(err)
		}
		return id
	}
	old := create(0)
	recent := create(time.Hour)
	candidate := create(3 * time.Hour)
	create(4 * time.Hour)
	incompatible := create(2 * time.Hour)
	if _, err := r.pool.Exec(ctx, `UPDATE benchmark_runs SET pgbench_version='other' WHERE run_group_id=$1`, incompatible); err != nil {
		t.Fatal(err)
	}
	candidates, err := r.LoadChronologicalGroups(ctx, []uuid.UUID{candidate, recent})
	if err != nil {
		t.Fatal(err)
	}
	if candidates[0].ID != recent || candidates[1].ID != candidate {
		t.Fatal("groups are not chronological")
	}
	history, err := r.LoadHistory(ctx, candidates[1])
	if err != nil {
		t.Fatal(err)
	}
	if len(history) != 2 || history[0].ID != old || history[1].ID != recent {
		t.Fatalf("unexpected history: %+v", history)
	}
}
