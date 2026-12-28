package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"net"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"

	"github.com/google/uuid"
	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials/insecure"

	workerapi "github.com/yandex/odyssey/benchmarks/worker/api"
	"github.com/yandex/odyssey/benchmarks/worker/internal/client"
	"github.com/yandex/odyssey/benchmarks/worker/models"
	"github.com/yandex/odyssey/benchmarks/worker/parser"
	"github.com/yandex/odyssey/benchmarks/worker/storage"
)

type options struct {
	artifactsDir   string
	inputPath      string
	startedAt      string
	databaseURL    string
	scenario       string
	endpoint       string
	stand          string
	commit         string
	odysseyConfig  string
	postgresConfig string
	agents         string
	host           string
	port           uint
	db             string
	user           string
	clients        uint
	duration       uint
	progress       uint
	poll           time.Duration
}

func main() {
	var o options
	flag.StringVar(&o.artifactsDir, "artifacts-dir", "./benchmark-artifacts", "raw benchmark output directory")
	flag.StringVar(&o.inputPath, "input", "", "pgbench output file for local file mode")
	flag.StringVar(&o.startedAt, "started-at", "", "measurement start in RFC3339Nano for file import")
	flag.StringVar(&o.databaseURL, "database-url", os.Getenv("RESULTS_DATABASE_URL"), "results database URL")
	flag.StringVar(&o.scenario, "scenario", "pgbench", "benchmark scenario name")
	flag.StringVar(&o.endpoint, "endpoint", "odyssey", "benchmark endpoint: odyssey or direct-pg")
	flag.StringVar(&o.stand, "stand", "", "benchmark stand identifier")
	flag.StringVar(&o.commit, "commit-hash", "", "tested commit hash")
	flag.StringVar(&o.odysseyConfig, "odyssey-config", "", "effective Odyssey configuration snapshot")
	flag.StringVar(&o.postgresConfig, "postgres-config", "", "effective PostgreSQL configuration snapshot")
	flag.StringVar(&o.agents, "agents", "", "comma-separated load generator gRPC addresses")
	flag.StringVar(&o.host, "host", "127.0.0.1", "Odyssey host")
	flag.UintVar(&o.port, "port", 6432, "Odyssey port")
	flag.StringVar(&o.db, "db", "", "target database")
	flag.StringVar(&o.user, "user", "", "target PostgreSQL user")
	flag.UintVar(&o.clients, "clients", 1, "pgbench clients per load generator")
	flag.UintVar(&o.duration, "duration", 1, "pgbench duration in seconds")
	flag.UintVar(&o.progress, "progress", 1, "pgbench progress interval in seconds")
	flag.DurationVar(&o.poll, "poll", 200*time.Millisecond, "agent status polling interval")
	flag.Parse()

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	if err := run(ctx, o); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(ctx context.Context, o options) error {
	if err := checkOptions(o); err != nil {
		return err
	}
	benchmark, err := readRun(o.commit, o.stand, o.odysseyConfig, o.postgresConfig)
	if err != nil {
		return err
	}
	benchmark.RunGroupID = uuid.New()
	benchmark.Scenario = o.scenario
	benchmark.Endpoint = o.endpoint
	benchmark.Status = "running"
	benchmark.PgbenchArgs = map[string]any{
		"clients": o.clients, "duration": o.duration, "progress": o.progress,
		"host": o.host, "port": o.port, "db": o.db, "user": o.user,
		"warmup_seconds": 0, "protocol": "simple", "workload": "tpcb-like",
	}

	repository, err := storage.New(ctx, o.databaseURL)
	if err != nil {
		return err
	}
	defer repository.Close()
	if err := repository.EnsureSchema(ctx); err != nil {
		return err
	}
	if o.agents == "" {
		return importFile(ctx, o, repository, benchmark)
	}
	return measure(ctx, o, repository, benchmark)
}

func checkOptions(o options) error {
	if o.databaseURL == "" {
		return fmt.Errorf("-database-url or RESULTS_DATABASE_URL is required")
	}
	if o.agents == "" && o.inputPath == "" {
		return fmt.Errorf("either -agents or -input is required")
	}
	if o.agents != "" && (o.db == "" || o.user == "") {
		return fmt.Errorf("-db and -user are required with -agents")
	}
	if o.scenario != "pgbench" {
		return fmt.Errorf("only pgbench is supported")
	}
	if o.endpoint != "odyssey" && o.endpoint != "direct-pg" {
		return fmt.Errorf("endpoint must be odyssey or direct-pg")
	}
	if o.duration == 0 || o.duration > 86400 {
		return fmt.Errorf("duration must be between 1 and 86400")
	}
	return nil
}

func importFile(ctx context.Context, o options, repository *storage.PostgresRepository, benchmark models.BenchmarkRun) error {
	startedAt, err := time.Parse(time.RFC3339Nano, o.startedAt)
	if err != nil {
		return fmt.Errorf("file import requires -started-at in RFC3339Nano: %w", err)
	}
	data, err := os.ReadFile(o.inputPath)
	if err != nil {
		return err
	}
	runIDs, groupDir, err := createGroup(ctx, o, repository, benchmark, []string{"file"})
	if err != nil {
		return err
	}
	var parsed parser.PgbenchOutput
	err = writeRaw(groupDir, runIDs[0], string(data), "")
	if err == nil {
		parsed, err = parser.ParsePgbenchOutput(strings.NewReader(string(data)), startedAt)
	}
	return saveResult(repository, runIDs[0], "file", parsed, err, o.duration)
}

func measure(ctx context.Context, o options, repository *storage.PostgresRepository, benchmark models.BenchmarkRun) error {
	agents, err := parseAgents(o.agents)
	if err != nil {
		return err
	}
	generators := make([]client.Generator, len(agents))
	for i, address := range agents {
		connection, err := grpc.NewClient(address, grpc.WithTransportCredentials(insecure.NewCredentials()))
		if err != nil {
			return fmt.Errorf("connect to load generator %q: %w", address, err)
		}
		defer connection.Close()
		generators[i] = client.Generator{Address: address, Client: workerapi.NewLoadGeneratorClient(connection)}
		if err := client.CheckReachable(ctx, generators[i]); err != nil {
			return err
		}
	}
	if err := checkTarget(ctx, o.host, o.port, o.db, o.user); err != nil {
		return err
	}

	runIDs, groupDir, err := createGroup(ctx, o, repository, benchmark, agents)
	if err != nil {
		return err
	}
	for i := range generators {
		generators[i].RunID = runIDs[i].String()
	}
	results, runErr := client.RunMany(ctx, generators, client.RunRequest{
		Scenario: o.scenario, Host: o.host, Port: uint32(o.port), DB: o.db, User: o.user,
		Clients: uint32(o.clients), Duration: uint32(o.duration), Progress: uint32(o.progress), PollInterval: o.poll,
	})

	failure := runErr
	for i, id := range runIDs {
		var parsed parser.PgbenchOutput
		var err error
		if i < len(results) {
			err = writeRaw(groupDir, id, results[i].Result.Stdout, results[i].Result.Stderr)
			if err == nil {
				parsed, err = parseResult(results[i])
			}
		}
		err = saveResult(repository, id, agents[i], parsed, errors.Join(err, runErr), o.duration)
		failure = errors.Join(failure, err)
	}
	return failure
}

func createGroup(ctx context.Context, o options, repository *storage.PostgresRepository, benchmark models.BenchmarkRun, agents []string) ([]uuid.UUID, string, error) {
	runIDs, err := repository.CreateRuns(ctx, benchmark, agents)
	if err != nil {
		return nil, "", err
	}
	groupDir, err := createArtifactGroup(o.artifactsDir, benchmark.RunGroupID, runIDs)
	if err != nil {
		for _, id := range runIDs {
			err = errors.Join(err, repository.FailRun(ctx, id, time.Now().UTC(), err.Error()))
		}
		return nil, "", err
	}
	return runIDs, groupDir, nil
}

func parseAgents(list string) ([]string, error) {
	seen := map[string]bool{}
	var agents []string
	for _, address := range strings.Split(list, ",") {
		address = strings.TrimSpace(address)
		if _, _, err := net.SplitHostPort(address); err != nil {
			return nil, fmt.Errorf("invalid load generator address %q: %w", address, err)
		}
		if seen[address] {
			return nil, fmt.Errorf("duplicate load generator address %q", address)
		}
		seen[address] = true
		agents = append(agents, address)
	}
	return agents, nil
}

func parseResult(result client.GeneratorResult) (parser.PgbenchOutput, error) {
	if result.Err != nil {
		return parser.PgbenchOutput{}, result.Err
	}
	pgbench := result.Result
	if pgbench.State != "finished" || pgbench.ExitCode != 0 || pgbench.Error != "" {
		return parser.PgbenchOutput{}, fmt.Errorf("pgbench failed: state %q, exit code %d: %s", pgbench.State, pgbench.ExitCode, pgbench.Error)
	}
	startedAt := time.Unix(0, pgbench.StartedUnixNano).UTC()
	return parser.ParsePgbenchOutput(strings.NewReader(pgbench.Stderr+"\n"+pgbench.Stdout), startedAt)
}

func saveResult(repository *storage.PostgresRepository, runID uuid.UUID, agent string, parsed parser.PgbenchOutput, runErr error, duration uint) error {
	if runErr == nil {
		runErr = parser.ValidateOutput(parsed, time.Duration(duration)*time.Second)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	if err := repository.SaveResult(ctx, runID, buildResult(parsed, runErr)); err != nil {
		return errors.Join(runErr, err)
	}
	if runErr != nil {
		return fmt.Errorf("run %s on %s failed: %w", runID, agent, runErr)
	}
	fmt.Printf("saved benchmark run %s on %s: %d samples\n", runID, agent, len(parsed.Samples))
	return nil
}

func buildResult(parsed parser.PgbenchOutput, runErr error) models.BenchmarkRunResult {
	result := models.BenchmarkRunResult{
		Version: parsed.Version, FinishedAt: time.Now().UTC(), TotalTransactions: parsed.TotalTransactions,
		Summary: parsed.Summary, Samples: parsed.Samples,
	}
	if len(parsed.Samples) > 0 {
		result.StartedAt = &parsed.Samples[0].IntervalStart
	}
	if runErr != nil {
		message := runErr.Error()
		result.ErrorMessage = &message
	}
	return result
}
