package parser

import (
	"bufio"
	"fmt"
	"io"
	"math"
	"regexp"
	"strconv"
	"strings"
	"time"

	"github.com/yandex/odyssey/benchmarks/worker/models"
)

const (
	number        = `([0-9]+(?:\.[0-9]+)?)`
	tpsDefinition = "without initial connection time"
)

var (
	versionLine  = regexp.MustCompile(`^pgbench \(([1-9].*)\)$`)
	progressLine = regexp.MustCompile(`^progress: ` + number + ` s, ` + number + ` tps, lat ` + number + ` ms stddev ` + number + `, ([0-9]+) failed$`)

	totalLine          = regexp.MustCompile(`^number of transactions actually processed: ([0-9]+)$`)
	failedLine         = regexp.MustCompile(`^number of failed transactions: ([0-9]+) \(`)
	durationLine       = regexp.MustCompile(`^duration: ` + number + ` s$`)
	actualDurationLine = regexp.MustCompile(`^duration actually processed: ` + number + ` s$`)
	latencyLine        = regexp.MustCompile(`^latency average = ` + number + ` ms`)
	tpsLine            = regexp.MustCompile(`^tps = ` + number + ` \(` + tpsDefinition + `\)$`)
)

type PgbenchOutput struct {
	Version           string
	Samples           []models.BenchmarkSample
	TotalTransactions *int64
	Summary           models.PgbenchSummary
}

func ParsePgbenchOutput(r io.Reader, start time.Time) (PgbenchOutput, error) {
	var output PgbenchOutput
	elapsed := 0.0
	scanner := bufio.NewScanner(r)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if strings.HasPrefix(line, "progress:") {
			sample, sampleEnd, err := parseProgress(line, start, elapsed)
			if err != nil {
				return PgbenchOutput{}, err
			}
			output.Samples = append(output.Samples, sample)
			elapsed = sampleEnd
			continue
		}
		if err := parseSummary(line, &output); err != nil {
			return PgbenchOutput{}, err
		}
	}
	if err := scanner.Err(); err != nil {
		return PgbenchOutput{}, fmt.Errorf("read pgbench output: %w", err)
	}
	if len(output.Samples) == 0 {
		return PgbenchOutput{}, fmt.Errorf("pgbench output has no progress lines")
	}
	return output, nil
}

func parseProgress(line string, start time.Time, previousEnd float64) (models.BenchmarkSample, float64, error) {
	match := progressLine.FindStringSubmatch(line)
	if match == nil {
		return models.BenchmarkSample{}, 0, fmt.Errorf("malformed pgbench progress line %q", line)
	}
	var values [4]float64
	for i := range values {
		value, err := strconv.ParseFloat(match[i+1], 64)
		if err != nil {
			return models.BenchmarkSample{}, 0, fmt.Errorf("pgbench progress line %q: %w", line, err)
		}
		values[i] = value
	}
	failed, err := strconv.ParseInt(match[5], 10, 64)
	if err != nil {
		return models.BenchmarkSample{}, 0, fmt.Errorf("pgbench progress line %q: %w", line, err)
	}
	end, tps, latencyMS, stddevMS := values[0], values[1], values[2], values[3]
	seconds := end - previousEnd
	if seconds <= 0 {
		return models.BenchmarkSample{}, 0, fmt.Errorf("pgbench progress time does not increase: %q", line)
	}

	transactions := math.Round(tps * seconds)
	latencyUS, stddevUS := latencyMS*1000, stddevMS*1000
	return models.BenchmarkSample{
		IntervalStart:      start.Add(time.Duration(previousEnd * float64(time.Second))),
		IntervalSeconds:    seconds,
		NumTransactions:    int64(transactions),
		FailedTransactions: failed,
		LatencySumUS:       int64(math.Round(latencyUS * transactions)),
		LatencySumSqUS:     int64(math.Round((latencyUS*latencyUS + stddevUS*stddevUS) * transactions)),
		TPS:                tps,
		LatencyAvgMS:       &latencyMS,
		LatencyStddevMS:    &stddevMS,
	}, end, nil
}

func parseSummary(line string, output *PgbenchOutput) error {
	if match := versionLine.FindStringSubmatch(line); match != nil {
		output.Version = match[1]
		return nil
	}
	summary := &output.Summary
	var err error
	if match := totalLine.FindStringSubmatch(line); match != nil {
		output.TotalTransactions, err = parseInt(match[1])
	} else if match := failedLine.FindStringSubmatch(line); match != nil {
		summary.FailedTransactions, err = parseInt(match[1])
	} else if match := actualDurationLine.FindStringSubmatch(line); match != nil {
		summary.DurationSeconds, err = parseFloat(match[1])
		summary.DurationSource = "actual"
	} else if match := durationLine.FindStringSubmatch(line); match != nil && summary.DurationSource != "actual" {
		summary.DurationSeconds, err = parseFloat(match[1])
		summary.DurationSource = "requested"
	} else if match := latencyLine.FindStringSubmatch(line); match != nil {
		summary.LatencyAvgMS, err = parseFloat(match[1])
	} else if match := tpsLine.FindStringSubmatch(line); match != nil {
		summary.TPS, err = parseFloat(match[1])
		summary.TPSDefinition = tpsDefinition
	}
	if err != nil {
		return fmt.Errorf("pgbench summary line %q: %w", line, err)
	}
	return nil
}

func parseInt(text string) (*int64, error) {
	value, err := strconv.ParseInt(text, 10, 64)
	return &value, err
}

func parseFloat(text string) (*float64, error) {
	value, err := strconv.ParseFloat(text, 64)
	return &value, err
}

func ValidateOutput(output PgbenchOutput, expected time.Duration) error {
	summary := output.Summary
	if output.Version == "" {
		return fmt.Errorf("pgbench output has no version")
	}
	if output.TotalTransactions == nil || summary.FailedTransactions == nil || summary.DurationSeconds == nil || summary.TPS == nil || summary.LatencyAvgMS == nil {
		return fmt.Errorf("pgbench output has an incomplete final summary")
	}
	if *output.TotalTransactions <= 0 {
		return fmt.Errorf("pgbench processed no transactions")
	}
	if *summary.FailedTransactions != 0 {
		return fmt.Errorf("pgbench reported %d failed transactions", *summary.FailedTransactions)
	}

	measured := 0.0
	for _, sample := range output.Samples {
		if sample.FailedTransactions != 0 {
			return fmt.Errorf("pgbench reported %d failed transactions in a progress line", sample.FailedTransactions)
		}
		measured += sample.IntervalSeconds
	}
	tolerance := math.Max(1, expected.Seconds()*0.1)
	for _, seconds := range []float64{*summary.DurationSeconds, measured} {
		if seconds <= 0 || math.Abs(seconds-expected.Seconds()) > tolerance {
			return fmt.Errorf("pgbench ran for %.3fs, expected %s", seconds, expected)
		}
	}
	return nil
}
