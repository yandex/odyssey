package storage

import (
	"context"
	"encoding/json"
	"fmt"
	"time"

	"github.com/google/uuid"
	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgxpool"

	"github.com/yandex/odyssey/benchmarks/worker/models"
)

type PostgresRepository struct {
	pool *pgxpool.Pool
}

func New(ctx context.Context, databaseURL string) (*PostgresRepository, error) {
	if databaseURL == "" {
		return nil, fmt.Errorf("database URL is empty")
	}
	pool, err := pgxpool.New(ctx, databaseURL)
	if err != nil {
		return nil, fmt.Errorf("create results database pool: %w", err)
	}
	if err := pool.Ping(ctx); err != nil {
		pool.Close()
		return nil, fmt.Errorf("ping results database: %w", err)
	}
	return &PostgresRepository{pool: pool}, nil
}

func (r *PostgresRepository) Close() {
	r.pool.Close()
}

func createRun(ctx context.Context, tx pgx.Tx, run models.BenchmarkRun) error {
	args, err := json.Marshal(run.PgbenchArgs)
	if err != nil {
		return fmt.Errorf("marshal pgbench arguments: %w", err)
	}
	_, err = tx.Exec(ctx, createRunQuery,
		run.ID, run.CommitHash, run.Scenario, run.Status, run.Endpoint, args, run.StandID,
		run.OdysseyConfig, run.OdysseyConfigHash, run.PostgresConfig, run.PostgresConfigHash,
		run.RunGroupID, run.AgentAddress, run.ExpectedGenerators,
	)
	if err != nil {
		return fmt.Errorf("create benchmark run %s: %w", run.ID, err)
	}
	return nil
}

func (r *PostgresRepository) CreateRuns(ctx context.Context, run models.BenchmarkRun, agents []string) ([]uuid.UUID, error) {
	tx, err := r.pool.Begin(ctx)
	if err != nil {
		return nil, fmt.Errorf("begin create runs transaction: %w", err)
	}
	defer tx.Rollback(context.Background())
	run.ExpectedGenerators = len(agents)
	ids := make([]uuid.UUID, len(agents))
	for i, agent := range agents {
		run.ID = uuid.New()
		run.AgentAddress = agent
		if err := createRun(ctx, tx, run); err != nil {
			return nil, err
		}
		ids[i] = run.ID
	}
	if err := tx.Commit(ctx); err != nil {
		return nil, fmt.Errorf("commit benchmark group %s: %w", run.RunGroupID, err)
	}
	return ids, nil
}

func (r *PostgresRepository) SaveResult(ctx context.Context, runID uuid.UUID, result models.BenchmarkRunResult) error {
	tx, err := r.pool.Begin(ctx)
	if err != nil {
		return fmt.Errorf("begin save result transaction: %w", err)
	}
	defer tx.Rollback(context.Background())
	status := "succeeded"
	if result.ErrorMessage != nil {
		status = "failed"
	}
	summary := result.Summary
	tag, err := tx.Exec(ctx, saveResultQuery, runID, result.Version, result.StartedAt,
		result.FinishedAt, result.TotalTransactions, summary.FailedTransactions,
		summary.DurationSeconds, summary.DurationSource, summary.TPS, summary.TPSDefinition,
		summary.LatencyAvgMS, status, result.ErrorMessage)
	if err != nil {
		return fmt.Errorf("save benchmark result %s: %w", runID, err)
	}
	if tag.RowsAffected() != 1 {
		return fmt.Errorf("benchmark run %s not found", runID)
	}
	if err := saveSamples(ctx, tx, runID, result.Samples); err != nil {
		return err
	}
	if err := tx.Commit(ctx); err != nil {
		return fmt.Errorf("commit benchmark result %s: %w", runID, err)
	}
	return nil
}

func saveSamples(ctx context.Context, tx pgx.Tx, runID uuid.UUID, samples []models.BenchmarkSample) error {
	rows := make([][]any, len(samples))
	for i, sample := range samples {
		rows[i] = []any{
			runID, sample.IntervalStart, sample.IntervalSeconds, sample.NumTransactions,
			sample.LatencySumUS, sample.LatencySumSqUS, sample.LatencyMinUS, sample.LatencyMaxUS,
			sample.TPS, sample.LatencyAvgMS, sample.LatencyStddevMS, sample.FailedTransactions,
		}
	}
	_, err := tx.CopyFrom(
		ctx,
		pgx.Identifier{"benchmark_samples"},
		benchmarkSampleColumns,
		pgx.CopyFromRows(rows),
	)
	if err != nil {
		return fmt.Errorf("save samples for run %s: %w", runID, err)
	}
	return nil
}

func (r *PostgresRepository) FailRun(ctx context.Context, runID uuid.UUID, finishedAt time.Time, message string) error {
	_, err := r.pool.Exec(ctx, `UPDATE benchmark_runs
		SET status = 'failed', finished_at = $2, error_message = $3 WHERE id = $1`, runID, finishedAt, message)
	if err != nil {
		return fmt.Errorf("mark benchmark run %s as failed: %w", runID, err)
	}
	return nil
}
