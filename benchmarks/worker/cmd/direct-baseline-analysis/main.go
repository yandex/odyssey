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

func main() {
	os.Exit(run(os.Args[1:], os.Stdout, os.Stderr))
}

func run(args []string, stdout, stderr io.Writer) int {
	flags := flag.NewFlagSet("direct-baseline-analysis", flag.ContinueOnError)
	flags.SetOutput(stderr)
	baselineList := flags.String("baseline", "", "Comma-separated direct PostgreSQL benchmark group UUIDs")
	candidateList := flags.String("candidate", "", "Comma-separated Odyssey benchmark group UUIDs")
	databaseURL := flags.String("database-url", os.Getenv("RESULTS_DATABASE_URL"), "Results database URL")
	output := flags.String("output", "", "Write JSON to this file (mode 0600) instead of stdout")
	if err := flags.Parse(args); err != nil {
		if err == flag.ErrHelp {
			return 0
		}
		return 4
	}
	fail := func(err error) int {
		fmt.Fprintln(stderr, err)
		return 4
	}
	if flags.NArg() != 0 {
		return fail(fmt.Errorf("unexpected positional arguments: %v", flags.Args()))
	}
	baselineIDs, err := parseUUIDs(*baselineList)
	if err != nil {
		return fail(fmt.Errorf("baseline: %w", err))
	}
	candidateIDs, err := parseUUIDs(*candidateList)
	if err != nil {
		return fail(fmt.Errorf("candidate: %w", err))
	}
	seen := make(map[uuid.UUID]bool, len(baselineIDs)+len(candidateIDs))
	for _, ids := range [][]uuid.UUID{baselineIDs, candidateIDs} {
		for _, id := range ids {
			if seen[id] {
				return fail(fmt.Errorf("duplicate group ID: %s", id))
			}
			seen[id] = true
		}
	}
	if strings.TrimSpace(*databaseURL) == "" {
		return fail(fmt.Errorf("-database-url or RESULTS_DATABASE_URL is required"))
	}

	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	repository, err := storage.New(ctx, *databaseURL)
	if err != nil {
		return fail(err)
	}
	defer repository.Close()
	if err := repository.EnsureSchema(ctx); err != nil {
		return fail(err)
	}
	baseline, err := repository.LoadAnalysisGroups(ctx, baselineIDs)
	if err != nil {
		return fail(fmt.Errorf("load direct PostgreSQL groups: %w", err))
	}
	candidate, err := repository.LoadAnalysisGroups(ctx, candidateIDs)
	if err != nil {
		return fail(fmt.Errorf("load Odyssey groups: %w", err))
	}
	report, err := analysis.CompareDirect(baseline, candidate)
	if err != nil {
		return fail(err)
	}
	comparisonID, err := repository.SaveOverheadComparison(ctx, report)
	if err != nil {
		return fail(err)
	}
	result := struct {
		ID     uuid.UUID               `json:"comparison_id"`
		Report analysis.OverheadReport `json:"report"`
	}{ID: comparisonID, Report: report}
	if *output == "" {
		if err := json.NewEncoder(stdout).Encode(result); err != nil {
			return fail(fmt.Errorf("write JSON to stdout: %w", err))
		}
		return 0
	}
	file, err := os.OpenFile(*output, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0600)
	if err != nil {
		return fail(fmt.Errorf("open output file: %w", err))
	}
	if err := file.Chmod(0600); err != nil {
		_ = file.Close()
		return fail(fmt.Errorf("set output permissions: %w", err))
	}
	writeErr := json.NewEncoder(file).Encode(result)
	closeErr := file.Close()
	if writeErr != nil {
		return fail(fmt.Errorf("write JSON file: %w", writeErr))
	}
	if closeErr != nil {
		return fail(fmt.Errorf("close output file: %w", closeErr))
	}
	return 0
}

func parseUUIDs(value string) ([]uuid.UUID, error) {
	if strings.TrimSpace(value) == "" {
		return nil, fmt.Errorf("group UUIDs are required")
	}
	parts := strings.Split(value, ",")
	ids := make([]uuid.UUID, 0, len(parts))
	for _, part := range parts {
		id, err := uuid.Parse(strings.TrimSpace(part))
		if err != nil {
			return nil, fmt.Errorf("invalid group UUID %q: %w", part, err)
		}
		ids = append(ids, id)
	}
	return ids, nil
}
