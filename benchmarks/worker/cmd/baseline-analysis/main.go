package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"os"
	"strings"
	"time"

	"github.com/google/uuid"
	"github.com/yandex/odyssey/benchmarks/worker/analysis"
	"github.com/yandex/odyssey/benchmarks/worker/storage"
)

const exitError = 4

var exitCodes = map[string]int{
	"no_regression":      0,
	"regression":         1,
	"insufficient_data":  2,
	"invalid_experiment": 3,
}

type options struct {
	baseline    []uuid.UUID
	candidate   []uuid.UUID
	threshold   float64
	databaseURL string
	output      string
}

type result struct {
	ID     uuid.UUID       `json:"comparison_id"`
	Report analysis.Report `json:"report"`
}

func main() {
	os.Exit(run(os.Args[1:], os.Stdout, os.Stderr))
}

func run(args []string, stdout, stderr io.Writer) int {
	options, err := parseOptions(args, stderr)
	if err == flag.ErrHelp {
		return 0
	}
	if err != nil {
		fmt.Fprintln(stderr, err)
		return exitError
	}
	result, err := compare(options)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return exitError
	}
	data, err := json.Marshal(result)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return exitError
	}
	data = append(data, '\n')
	if options.output == "" {
		_, err = stdout.Write(data)
	} else {
		err = os.WriteFile(options.output, data, 0600)
	}
	if err != nil {
		fmt.Fprintln(stderr, err)
		return exitError
	}
	return exitCodes[result.Report.Verdict]
}

func parseOptions(args []string, stderr io.Writer) (options, error) {
	var parsed options
	flags := flag.NewFlagSet("baseline-analysis", flag.ContinueOnError)
	flags.SetOutput(stderr)
	baseline := flags.String("baseline", "", "Optional comma-separated baseline group UUIDs (defaults to latest compatible commit in history)")
	candidate := flags.String("candidate", "", "Required comma-separated candidate group UUIDs")
	flags.Float64Var(&parsed.threshold, "threshold-percent", 0, "Required regression threshold, strictly between 0 and 100")
	flags.StringVar(&parsed.databaseURL, "database-url", os.Getenv("RESULTS_DATABASE_URL"), "Results database URL (defaults to RESULTS_DATABASE_URL)")
	flags.StringVar(&parsed.output, "output", "", "Write JSON to this file (mode 0600) instead of stdout")
	if err := flags.Parse(args); err != nil {
		return parsed, err
	}
	if flags.NArg() != 0 {
		return parsed, fmt.Errorf("unexpected positional arguments: %v", flags.Args())
	}

	var err error
	if *baseline != "" {
		if parsed.baseline, err = parseUUIDs(*baseline); err != nil {
			return parsed, fmt.Errorf("baseline: %w", err)
		}
	}
	if parsed.candidate, err = parseUUIDs(*candidate); err != nil {
		return parsed, fmt.Errorf("candidate: %w", err)
	}
	if !(parsed.threshold > 0 && parsed.threshold < 100) {
		return parsed, fmt.Errorf("threshold percent must be between 0 and 100 exclusive")
	}
	if parsed.databaseURL == "" {
		return parsed, fmt.Errorf("-database-url or RESULTS_DATABASE_URL is required")
	}
	return parsed, nil
}

func compare(options options) (result, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	repository, err := storage.New(ctx, options.databaseURL)
	if err != nil {
		return result{}, err
	}
	defer repository.Close()
	if err := repository.EnsureSchema(ctx); err != nil {
		return result{}, err
	}

	candidate, err := repository.LoadChronologicalGroups(ctx, options.candidate)
	if err != nil {
		return result{}, fmt.Errorf("load candidate: %w", err)
	}
	var baseline, history []analysis.Group
	if len(options.baseline) > 0 {
		baseline, err = repository.LoadChronologicalGroups(ctx, options.baseline)
		history = baseline
	} else {
		history, err = repository.LoadHistory(ctx, candidate[0])
		baseline = latestCommit(history)
	}
	if err != nil {
		return result{}, fmt.Errorf("load baseline: %w", err)
	}

	report, err := analysis.Compare(baseline, candidate, history, options.threshold)
	if err != nil {
		return result{}, err
	}
	id, err := repository.SaveComparison(ctx, report)
	return result{ID: id, Report: report}, err
}

func latestCommit(history []analysis.Group) []analysis.Group {
	start := len(history)
	for start > 0 && history[start-1].Commit == history[len(history)-1].Commit {
		start--
	}
	return history[start:]
}

func parseUUIDs(value string) ([]uuid.UUID, error) {
	var ids []uuid.UUID
	seen := map[uuid.UUID]bool{}
	for _, part := range strings.Split(value, ",") {
		id, err := uuid.Parse(strings.TrimSpace(part))
		if err != nil {
			return nil, fmt.Errorf("invalid group UUID %q: %w", part, err)
		}
		if seen[id] {
			return nil, fmt.Errorf("duplicate group ID: %s", id)
		}
		seen[id] = true
		ids = append(ids, id)
	}
	return ids, nil
}
