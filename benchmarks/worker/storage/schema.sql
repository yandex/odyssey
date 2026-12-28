CREATE TABLE IF NOT EXISTS benchmark_runs (
    id UUID PRIMARY KEY,
    commit_hash TEXT,
    scenario TEXT NOT NULL,
    status TEXT NOT NULL,
    endpoint TEXT NOT NULL DEFAULT 'odyssey',
    pgbench_version TEXT,
    pgbench_args JSONB NOT NULL DEFAULT '{}'::jsonb,
    config JSONB NOT NULL DEFAULT '{}'::jsonb,
    stand JSONB,
    started_at TIMESTAMPTZ,
    finished_at TIMESTAMPTZ,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    error_message TEXT,
    total_transactions BIGINT,
    stand_id TEXT,
    odyssey_config TEXT,
    odyssey_config_sha256 TEXT,
    postgres_config TEXT,
    postgres_config_sha256 TEXT,
    run_group_id UUID,
    agent_address TEXT,
    expected_generators INTEGER
);

DO $$
BEGIN
    IF EXISTS (SELECT FROM information_schema.columns
               WHERE table_schema = current_schema() AND table_name = 'benchmark_runs' AND column_name = 'environment_id') THEN
        ALTER TABLE benchmark_runs RENAME COLUMN environment_id TO stand_id;
    END IF;
    IF EXISTS (SELECT FROM information_schema.columns
               WHERE table_schema = current_schema() AND table_name = 'benchmark_runs' AND column_name = 'environment') THEN
        ALTER TABLE benchmark_runs RENAME COLUMN environment TO stand;
    END IF;
    IF EXISTS (SELECT FROM information_schema.columns
               WHERE table_schema = current_schema() AND table_name = 'benchmark_groups' AND column_name = 'environment_id') THEN
        ALTER VIEW benchmark_groups RENAME COLUMN environment_id TO stand_id;
    END IF;
END $$;

ALTER TABLE benchmark_runs
    ADD COLUMN IF NOT EXISTS endpoint TEXT NOT NULL DEFAULT 'odyssey',
    ADD COLUMN IF NOT EXISTS config JSONB NOT NULL DEFAULT '{}'::jsonb,
    ADD COLUMN IF NOT EXISTS stand JSONB,
    ADD COLUMN IF NOT EXISTS total_transactions BIGINT,
    ADD COLUMN IF NOT EXISTS stand_id TEXT,
    ADD COLUMN IF NOT EXISTS odyssey_config TEXT,
    ADD COLUMN IF NOT EXISTS odyssey_config_sha256 TEXT,
    ADD COLUMN IF NOT EXISTS postgres_config TEXT,
    ADD COLUMN IF NOT EXISTS postgres_config_sha256 TEXT,
    ADD COLUMN IF NOT EXISTS run_group_id UUID,
    ADD COLUMN IF NOT EXISTS agent_address TEXT,
    ADD COLUMN IF NOT EXISTS expected_generators INTEGER,
    ADD COLUMN IF NOT EXISTS summary_failed_transactions BIGINT,
    ADD COLUMN IF NOT EXISTS summary_duration_seconds DOUBLE PRECISION,
    ADD COLUMN IF NOT EXISTS summary_duration_source TEXT,
    ADD COLUMN IF NOT EXISTS summary_tps DOUBLE PRECISION,
    ADD COLUMN IF NOT EXISTS summary_tps_definition TEXT,
    ADD COLUMN IF NOT EXISTS summary_latency_avg_ms DOUBLE PRECISION;

ALTER TABLE benchmark_runs DROP CONSTRAINT IF EXISTS benchmark_runs_summary_check;
ALTER TABLE benchmark_runs
    ADD CONSTRAINT benchmark_runs_summary_check CHECK (
        summary_failed_transactions >= 0
        AND (summary_duration_seconds > 0 AND summary_duration_seconds < 'Infinity'::float8)
        AND summary_duration_source IN ('requested', 'actual')
        AND (summary_tps >= 0 AND summary_tps < 'Infinity'::float8)
        AND (summary_latency_avg_ms >= 0 AND summary_latency_avg_ms < 'Infinity'::float8)
    );

ALTER TABLE benchmark_runs DROP CONSTRAINT IF EXISTS benchmark_runs_status_check;
ALTER TABLE benchmark_runs
    ADD CONSTRAINT benchmark_runs_status_check
    CHECK (status IN ('queued', 'running', 'collecting', 'uploading', 'succeeded', 'failed', 'cancelled'));

ALTER TABLE benchmark_runs DROP CONSTRAINT IF EXISTS benchmark_runs_endpoint_check;
ALTER TABLE benchmark_runs
    ADD CONSTRAINT benchmark_runs_endpoint_check
    CHECK (endpoint IN ('odyssey', 'direct-pg'));

ALTER TABLE benchmark_runs DROP CONSTRAINT IF EXISTS benchmark_runs_total_transactions_check;
ALTER TABLE benchmark_runs
    ADD CONSTRAINT benchmark_runs_total_transactions_check CHECK (total_transactions >= 0);

CREATE INDEX IF NOT EXISTS benchmark_runs_group_idx ON benchmark_runs (run_group_id);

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
);

ALTER TABLE benchmark_samples
    ADD COLUMN IF NOT EXISTS failed_transactions BIGINT NOT NULL DEFAULT 0;

ALTER TABLE benchmark_samples DROP CONSTRAINT IF EXISTS benchmark_samples_failed_transactions_check;
ALTER TABLE benchmark_samples
    ADD CONSTRAINT benchmark_samples_failed_transactions_check CHECK (failed_transactions >= 0);

CREATE OR REPLACE VIEW benchmark_groups AS
WITH groups AS (
    SELECT r.run_group_id,
           min(r.stand_id) AS stand_id,
           min(r.commit_hash) AS commit_hash,
           min(r.endpoint) AS endpoint,
           min(r.created_at) AS created_at,
           count(*) AS generators,
           count(*) FILTER (WHERE r.status = 'succeeded') AS succeeded,
           coalesce(
               count(*) = min(r.expected_generators)
               AND count(r.expected_generators) = count(*)
               AND min(r.expected_generators) > 0
               AND min(r.expected_generators) = max(r.expected_generators)
               AND count(DISTINCT r.endpoint) = 1
               AND count(DISTINCT r.agent_address) = count(*)
               AND bool_and(r.status = 'succeeded'
                   AND r.total_transactions IS NOT NULL
                   AND r.summary_failed_transactions IS NOT NULL
                   AND r.summary_failed_transactions = 0
                   AND r.summary_duration_seconds IS NOT NULL
                   AND r.summary_duration_source IS NOT NULL
                   AND r.summary_tps IS NOT NULL
                   AND r.summary_tps_definition IS NOT NULL
                   AND r.summary_latency_avg_ms IS NOT NULL),
               false) AS valid,
           sum(r.total_transactions) AS total_transactions,
           sum(r.summary_tps) AS tps,
           sum(r.summary_latency_avg_ms * r.total_transactions) / NULLIF(sum(r.total_transactions), 0)::float8 AS latency_avg_ms,
           sum(r.summary_failed_transactions) AS failed_transactions
    FROM benchmark_runs r
    WHERE r.run_group_id IS NOT NULL
    GROUP BY r.run_group_id
)
SELECT run_group_id,
       stand_id,
       commit_hash,
       created_at,
       generators,
       succeeded,
       valid,
       CASE WHEN valid THEN total_transactions END AS total_transactions,
       CASE WHEN valid THEN tps END AS tps,
       CASE WHEN valid THEN latency_avg_ms END AS latency_avg_ms,
       CASE WHEN valid THEN failed_transactions END AS failed_transactions,
       endpoint
FROM groups;

CREATE TABLE IF NOT EXISTS benchmark_comparisons (
    id UUID PRIMARY KEY,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    report JSONB NOT NULL
);
