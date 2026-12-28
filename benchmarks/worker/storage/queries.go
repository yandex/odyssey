package storage

const (
	createRunQuery = `
		INSERT INTO benchmark_runs
			(id, commit_hash, scenario, status, endpoint, pgbench_args, config, stand_id,
			odyssey_config, odyssey_config_sha256, postgres_config, postgres_config_sha256,
			run_group_id, agent_address, expected_generators)
		VALUES ($1, $2, $3, $4, COALESCE(NULLIF($5, ''), 'odyssey'), $6::jsonb, $6::jsonb, $7, $8, $9, $10, $11, $12, $13, $14)
	`

	saveResultQuery = `
		UPDATE benchmark_runs
		SET pgbench_version = $2,
			started_at = COALESCE($3::timestamptz, started_at),
			finished_at = $4,
			total_transactions = $5,
			summary_failed_transactions = $6,
			summary_duration_seconds = $7,
			summary_duration_source = NULLIF($8, ''),
			summary_tps = $9,
			summary_tps_definition = NULLIF($10, ''),
			summary_latency_avg_ms = $11,
			status = $12,
			error_message = $13
		WHERE id = $1
	`
)

var benchmarkSampleColumns = []string{
	"run_id",
	"interval_start",
	"interval_seconds",
	"num_transactions",
	"latency_sum_us",
	"latency_sum_sq_us2",
	"latency_min_us",
	"latency_max_us",
	"tps",
	"latency_avg_ms",
	"latency_stddev_ms",
	"failed_transactions",
}
