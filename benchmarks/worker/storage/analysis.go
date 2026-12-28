package storage

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"fmt"

	"github.com/google/uuid"
	"github.com/yandex/odyssey/benchmarks/worker/analysis"
)

func (r *PostgresRepository) LoadAnalysisGroups(ctx context.Context, ids []uuid.UUID) ([]analysis.Group, error) {
	groups := make([]analysis.Group, 0, len(ids))
	for _, id := range ids {
		group, err := r.loadAnalysisGroup(ctx, id)
		if err != nil {
			return nil, fmt.Errorf("load analysis group %s: %w", id, err)
		}
		groups = append(groups, group)
	}
	return groups, nil
}

func (r *PostgresRepository) loadAnalysisGroup(ctx context.Context, id uuid.UUID) (analysis.Group, error) {
	group := analysis.Group{ID: id}
	rows, err := r.pool.Query(ctx, `SELECT g.valid, coalesce(g.tps, 0), coalesce(g.latency_avg_ms, 0),
		coalesce(r.commit_hash, ''), coalesce(r.stand_id, ''), r.endpoint,
		coalesce(r.odyssey_config_sha256, ''), coalesce(r.postgres_config_sha256, ''),
		coalesce(r.pgbench_version, ''), r.scenario, r.pgbench_args,
		r.expected_generators, coalesce(r.agent_address, ''),
		coalesce(r.summary_duration_source, ''), coalesce(r.summary_tps_definition, '')
		FROM benchmark_groups g JOIN benchmark_runs r USING (run_group_id)
		WHERE g.run_group_id = $1 ORDER BY r.agent_address`, id)
	if err != nil {
		return group, err
	}
	defer rows.Close()

	var metadata, workload string
	var agents []string
	sameRuns := true
	for rows.Next() {
		var commit, stand, odysseyHash, postgresHash, version, scenario, agent, source, definition string
		var args map[string]any
		var expected *int
		if err := rows.Scan(&group.Valid, &group.TPS, &group.LatencyMS, &commit, &stand, &group.Endpoint,
			&odysseyHash, &postgresHash, &version, &scenario, &args,
			&expected, &agent, &source, &definition); err != nil {
			return group, err
		}
		fields := map[string]any{
			"stand": stand, "endpoint": group.Endpoint, "odyssey_config_sha256": odysseyHash,
			"postgres_config_sha256": postgresHash, "pgbench_version": version,
			"scenario": scenario, "pgbench_args": args, "expected_generators": expected,
			"duration_source": source, "duration_seconds": args["duration"], "tps_definition": definition,
		}
		data, err := json.Marshal(fields)
		if err != nil {
			return group, err
		}
		delete(fields, "endpoint")
		delete(fields, "odyssey_config_sha256")
		delete(args, "host")
		delete(args, "port")
		workloadData, err := json.Marshal(fields)
		if err != nil {
			return group, err
		}
		if len(agents) == 0 {
			group.Commit = commit
			metadata = string(data)
			workload = string(workloadData)
		} else if commit != group.Commit || string(data) != metadata {
			sameRuns = false
		}
		agents = append(agents, agent)
	}
	if err := rows.Err(); err != nil {
		return group, err
	}
	if len(agents) == 0 {
		return group, fmt.Errorf("not found")
	}
	group.Valid = group.Valid && sameRuns

	profile, err := json.Marshal(struct {
		Metadata json.RawMessage `json:"metadata"`
		Agents   []string        `json:"agents"`
	}{json.RawMessage(metadata), agents})
	if err != nil {
		return group, err
	}
	group.Profile = fmt.Sprintf("%x", sha256.Sum256(profile))
	group.WorkloadProfile = fmt.Sprintf("%x", sha256.Sum256([]byte(workload)))
	return group, nil
}

func (r *PostgresRepository) SaveComparison(ctx context.Context, report analysis.Report) (uuid.UUID, error) {
	return r.saveComparison(ctx, report)
}

func (r *PostgresRepository) SaveOverheadComparison(ctx context.Context, report analysis.OverheadReport) (uuid.UUID, error) {
	return r.saveComparison(ctx, report)
}

func (r *PostgresRepository) saveComparison(ctx context.Context, report any) (uuid.UUID, error) {
	data, err := json.Marshal(report)
	if err != nil {
		return uuid.Nil, fmt.Errorf("encode comparison report: %w", err)
	}
	id := uuid.New()
	if _, err := r.pool.Exec(ctx, `INSERT INTO benchmark_comparisons (id, report) VALUES ($1, $2)`, id, data); err != nil {
		return uuid.Nil, fmt.Errorf("save comparison %s: %w", id, err)
	}
	return id, nil
}
