package parser

import (
	"errors"
	"strings"
	"testing"
	"testing/iotest"
	"time"
)

const pg16Output = `pgbench (16.16 (Ubuntu 16.16-0ubuntu0.24.04.1), server 16.15)
progress: 30.0 s, 230.4 tps, lat 17.412 ms stddev 11.347, 0 failed
progress: 60.0 s, 226.4 tps, lat 17.648 ms stddev 12.097, 0 failed
transaction type: <builtin: TPC-B (sort of)>
duration: 60 s
number of transactions actually processed: 13686
number of failed transactions: 0 (0.000%)
latency average = 17.533 ms
latency stddev = 11.692 ms
initial connection time = 7.725 ms
tps = 228.086581 (without initial connection time)
`

func TestParseSummary(t *testing.T) {
	output, err := ParsePgbenchOutput(strings.NewReader(pg16Output), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if err := ValidateOutput(output, time.Minute); err != nil {
		t.Fatal(err)
	}
	summary := output.Summary
	if *output.TotalTransactions != 13686 || *summary.FailedTransactions != 0 || *summary.DurationSeconds != 60 || summary.DurationSource != "requested" || *summary.TPS != 228.086581 || *summary.LatencyAvgMS != 17.533 {
		t.Fatalf("unexpected summary: %+v", output)
	}
}

func TestParseSamples(t *testing.T) {
	start := time.Date(2026, 1, 2, 3, 4, 5, 0, time.UTC)
	output, err := ParsePgbenchOutput(strings.NewReader("progress: 1.0 s, 10.4 tps, lat 0.2 ms stddev 0.1, 0 failed\nprogress: 2.5 s, 20.2 tps, lat 0.3 ms stddev 0.2, 3 failed\n"), start)
	if err != nil || len(output.Samples) != 2 {
		t.Fatalf("output = %+v, err = %v", output, err)
	}
	first, last := output.Samples[0], output.Samples[1]
	if first.IntervalStart != start || first.IntervalSeconds != 1 || first.NumTransactions != 10 || first.TPS != 10.4 || first.LatencySumUS != 2000 || first.LatencySumSqUS != 500000 {
		t.Fatalf("unexpected first sample: %+v", first)
	}
	if last.IntervalStart != start.Add(time.Second) || last.IntervalSeconds != 1.5 || last.NumTransactions != 30 || last.FailedTransactions != 3 || last.LatencySumUS != 9000 || last.LatencySumSqUS != 3900000 {
		t.Fatalf("unexpected last sample: %+v", last)
	}
}

func TestParseErrors(t *testing.T) {
	const progress = "progress: 1 s, 1 tps, lat 0 ms stddev 0, 0 failed\n"
	for _, text := range []string{
		"", "pgbench (17.2)\n", "progress: malformed",
		"progress: 0 s, 1 tps, lat 0 ms stddev 0, 0 failed",
		progress + progress,
		progress + "number of transactions actually processed: 9223372036854775808",
	} {
		if _, err := ParsePgbenchOutput(strings.NewReader(text), time.Time{}); err == nil {
			t.Errorf("accepted %q", text)
		}
	}
	readError := errors.New("read failed")
	if _, err := ParsePgbenchOutput(iotest.ErrReader(readError), time.Time{}); !errors.Is(err, readError) {
		t.Fatalf("reader error = %v", err)
	}
}

func TestValidateOutput(t *testing.T) {
	for _, test := range []struct {
		name, old, new string
		expected       time.Duration
		valid          bool
	}{
		{name: "valid", expected: time.Minute, valid: true},
		{name: "within ten percent", expected: 66 * time.Second, valid: true},
		{name: "too short", expected: 70 * time.Second},
		{name: "too long", expected: 50 * time.Second},
		{name: "actual duration is preferred", old: "duration: 60 s", new: "duration: 999 s\nduration actually processed: 60 s", expected: time.Minute, valid: true},
		{name: "incomplete progress", old: "progress: 60.0 s", new: "progress: 40.0 s", expected: time.Minute},
		{name: "no version", old: "pgbench (", new: "other (", expected: time.Minute},
		{name: "no transactions", old: "processed: 13686", new: "processed: 0", expected: time.Minute},
		{name: "failed transactions", old: "failed transactions: 0", new: "failed transactions: 1", expected: time.Minute},
		{name: "failed transactions in progress", old: "12.097, 0 failed", new: "12.097, 1 failed", expected: time.Minute},
		{name: "missing failures", old: "number of failed transactions", new: "other", expected: time.Minute},
		{name: "malformed TPS", old: "tps = 228.086581", new: "tps = NaN", expected: time.Minute},
		{name: "other TPS definition", old: "without initial", new: "including", expected: time.Minute},
	} {
		t.Run(test.name, func(t *testing.T) {
			text := strings.Replace(pg16Output, test.old, test.new, 1)
			output, err := ParsePgbenchOutput(strings.NewReader(text), time.Now())
			if err != nil {
				t.Fatal(err)
			}
			if err := ValidateOutput(output, test.expected); (err == nil) != test.valid {
				t.Fatalf("valid = %v, err = %v", test.valid, err)
			}
		})
	}
}
