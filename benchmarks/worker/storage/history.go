package storage

import (
	"context"
	"fmt"
	"slices"

	"github.com/google/uuid"
	"github.com/jackc/pgx/v5"
	"github.com/yandex/odyssey/benchmarks/worker/analysis"
)

func (r *PostgresRepository) LoadChronologicalGroups(ctx context.Context, ids []uuid.UUID) ([]analysis.Group, error) {
	rows, err := r.pool.Query(ctx, `SELECT run_group_id FROM benchmark_groups
		WHERE run_group_id = ANY($1) ORDER BY created_at, run_group_id`, ids)
	if err != nil {
		return nil, fmt.Errorf("query chronological groups: %w", err)
	}
	orderedIDs, err := pgx.CollectRows(rows, pgx.RowTo[uuid.UUID])
	if err != nil {
		return nil, fmt.Errorf("read chronological group IDs: %w", err)
	}
	if len(orderedIDs) != len(ids) {
		return nil, fmt.Errorf("candidate groups not found: requested %d, found %d", len(ids), len(orderedIDs))
	}
	return r.LoadAnalysisGroups(ctx, orderedIDs)
}

func (r *PostgresRepository) LoadHistory(ctx context.Context, candidate analysis.Group) ([]analysis.Group, error) {
	rows, err := r.pool.Query(ctx, `SELECT g.run_group_id FROM benchmark_groups g
		JOIN benchmark_groups candidate ON candidate.run_group_id = $1
		WHERE g.created_at < candidate.created_at AND g.stand_id = candidate.stand_id
		ORDER BY g.created_at DESC, g.run_group_id DESC`, candidate.ID)
	if err != nil {
		return nil, fmt.Errorf("query history groups: %w", err)
	}
	ids, err := pgx.CollectRows(rows, pgx.RowTo[uuid.UUID])
	if err != nil {
		return nil, fmt.Errorf("read history group IDs: %w", err)
	}
	history := make([]analysis.Group, 0, 100)
	for _, id := range ids {
		group, err := r.loadAnalysisGroup(ctx, id)
		if err != nil {
			return nil, err
		}
		if !group.Valid || group.Profile != candidate.Profile {
			continue
		}
		history = append(history, group)
		if len(history) == 100 {
			break
		}
	}
	slices.Reverse(history)
	return history, nil
}
