package main

import (
	"errors"
	"strings"
	"testing"
	"time"

	"github.com/yandex/odyssey/benchmarks/worker/internal/client"
	"github.com/yandex/odyssey/benchmarks/worker/parser"
)

const validOutput = "progress: 3.0 s, 40.0 tps, lat 1.0 ms stddev 0.1, 0 failed\nnumber of transactions actually processed: 120\n"

func TestParseResult(t *testing.T) {
	valid := client.RunResult{State: "finished", Stderr: validOutput, StartedUnixNano: 1}
	if _, err := parseResult(client.GeneratorResult{Result: valid}); err != nil {
		t.Fatal(err)
	}
	cancelled, exited := valid, valid
	cancelled.State = "cancelled"
	exited.ExitCode = 1
	for _, result := range []client.GeneratorResult{{Result: cancelled}, {Result: exited}, {Err: errors.New("down")}} {
		if _, err := parseResult(result); err == nil {
			t.Errorf("accepted %+v", result)
		}
	}
}

func TestBuildResultKeepsMetricsOfFailedRun(t *testing.T) {
	parsed, err := parser.ParsePgbenchOutput(strings.NewReader(validOutput), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	result := buildResult(parsed, errors.New("too short"))
	if result.ErrorMessage == nil || result.StartedAt == nil || *result.TotalTransactions != 120 || len(result.Samples) != 1 {
		t.Fatalf("unexpected result: %+v", result)
	}
}
