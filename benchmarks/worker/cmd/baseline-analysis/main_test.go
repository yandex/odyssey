package main

import (
	"bytes"
	"strings"
	"testing"

	"github.com/google/uuid"
	"github.com/yandex/odyssey/benchmarks/worker/analysis"
)

func TestParseUUIDs(t *testing.T) {
	const first = "11111111-1111-4111-8111-111111111111"
	const second = "22222222-2222-4222-8222-222222222222"
	ids, err := parseUUIDs(" " + first + ", " + second + " ")
	if err != nil || len(ids) != 2 || ids[0] != uuid.MustParse(first) || ids[1] != uuid.MustParse(second) {
		t.Fatalf("parseUUIDs = %v, %v", ids, err)
	}
	for _, input := range []string{"", " ", "not-a-uuid", first + ",", "," + second} {
		if _, err := parseUUIDs(input); err == nil {
			t.Errorf("parseUUIDs(%q) succeeded", input)
		}
	}
}

func TestRunRejectsInvalidInputBeforeDatabase(t *testing.T) {
	t.Setenv("RESULTS_DATABASE_URL", "")
	const first = "11111111-1111-4111-8111-111111111111"
	const second = "22222222-2222-4222-8222-222222222222"
	for _, test := range []struct {
		name string
		args []string
		want string
	}{
		{"missing candidate", nil, "candidate:"},
		{"invalid baseline", []string{"-baseline", "not-a-uuid", "-candidate", second}, "baseline:"},
		{"candidate only missing threshold", []string{"-candidate", second}, "threshold percent"},
		{"candidate only missing database", []string{"-candidate", second, "-threshold-percent", "5"}, "RESULTS_DATABASE_URL is required"},
		{"candidate only duplicate", []string{"-candidate", second + "," + second}, "duplicate group ID"},
		{"baseline without candidate", []string{"-baseline", first}, "candidate:"},
		{"missing threshold", []string{"-baseline", first, "-candidate", second}, "threshold percent"},
		{"invalid threshold", []string{"-baseline", first, "-candidate", second, "-threshold-percent", "NaN"}, "threshold percent"},
		{"duplicate within side", []string{"-baseline", first + "," + first, "-candidate", second}, "duplicate group ID"},
		{"missing database", []string{"-baseline", first, "-candidate", second, "-threshold-percent", "5"}, "RESULTS_DATABASE_URL is required"},
	} {
		t.Run(test.name, func(t *testing.T) {
			var stdout, stderr bytes.Buffer
			if code := run(test.args, &stdout, &stderr); code != 4 {
				t.Fatalf("exit code = %d, stderr = %q", code, stderr.String())
			}
			if stdout.Len() != 0 || !strings.Contains(stderr.String(), test.want) {
				t.Fatalf("stdout = %q, stderr = %q; want %q", stdout.String(), stderr.String(), test.want)
			}
		})
	}
}

func TestLatestCommit(t *testing.T) {
	history := []analysis.Group{{Commit: "new"}, {Commit: "old"}, {Commit: "new"}, {Commit: "new"}}
	if got := latestCommit(history); len(got) != 2 {
		t.Fatalf("got %d groups, want the last 2", len(got))
	}
	if got := latestCommit(nil); len(got) != 0 {
		t.Fatalf("got %d groups for empty history", len(got))
	}
}
