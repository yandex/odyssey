package analysis

import "math"

type HistoryResult struct {
	History       []Group `json:"history"`
	Changes       []int   `json:"change_indexes"`
	MinSegment    int     `json:"min_segment"`
	Penalty       float64 `json:"penalty"`
	Verdict       string  `json:"verdict"`
	BeforeTPS     float64 `json:"before_tps"`
	AfterTPS      float64 `json:"after_tps"`
	ChangePercent float64 `json:"change_percent"`
}

func checkHistory(report *Report, history []Group) error {
	all := append(append([]Group{}, history...), report.Candidate...)
	values := make([]float64, len(all))
	for i, group := range all {
		values[i] = group.TPS
	}
	minSegment := min(len(history), len(report.Candidate))
	penalty := 3 * math.Log(float64(len(values)))
	changes, err := EDPELT(values, minSegment, penalty)
	if err != nil {
		return err
	}

	result := &HistoryResult{History: history, Changes: changes, MinSegment: minSegment, Penalty: penalty, Verdict: "no_change_detected"}
	report.EDPELT = result
	report.Verdict = "no_regression"
	report.Reason = "ED-PELT detected no change"

	start := 0
	for i, change := range changes {
		end := len(all)
		if i+1 < len(changes) {
			end = changes[i+1]
		}
		if change >= len(history) {
			result.BeforeTPS = meanTPS(all[start:change])
			result.AfterTPS = meanTPS(all[change:end])
			result.ChangePercent = changePercent(result.BeforeTPS, result.AfterTPS)
			if result.ChangePercent < -report.ThresholdPercent {
				result.Verdict = "regression"
				report.Verdict = "regression"
				report.Reason = "ED-PELT detected a TPS drop exceeding the configured threshold in the candidate"
				return nil
			}
			result.Verdict = "change_detected"
			report.Reason = "ED-PELT detected a change without a TPS drop exceeding the threshold"
		}
		start = change
	}
	return nil
}
