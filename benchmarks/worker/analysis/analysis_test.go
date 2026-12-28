package analysis

import (
	"math"
	"testing"

	"github.com/google/uuid"
)

func groups(commit string, values ...float64) []Group {
	result := make([]Group, len(values))
	for i, value := range values {
		result[i] = Group{ID: uuid.New(), Commit: commit, Profile: "profile", TPS: value, Valid: true}
	}
	return result
}

func TestCompare(t *testing.T) {
	history := groups("old", 100, 100, 100, 100, 100, 100, 100, 100, 100)
	for _, test := range []struct {
		name      string
		candidate []Group
		history   []Group
		threshold float64
		verdict   string
		edpelt    string
	}{
		{"drop", groups("new", 60, 60, 60), history, 10, "regression", "regression"},
		{"drop equal to threshold", groups("new", 70, 70, 70), history, 30, "no_regression", "change_detected"},
		{"stable", groups("new", 100, 100, 100), history, 10, "no_regression", "no_change_detected"},
		{"rise", groups("new", 150, 150, 150), history, 10, "no_regression", "change_detected"},
		{"mean drop without a change point", groups("new", 100, 100, 1), history[:3], 10, "no_regression", "no_change_detected"},
		{"no history", groups("new", 60, 60, 60), nil, 10, "insufficient_data", ""},
		{"short history", groups("new", 60, 60, 60), history[:2], 10, "insufficient_data", ""},
		{"short candidate", groups("new", 60, 60), history, 10, "insufficient_data", ""},
	} {
		t.Run(test.name, func(t *testing.T) {
			report, err := Compare(history[:3], test.candidate, test.history, test.threshold)
			if err != nil {
				t.Fatal(err)
			}
			edpelt := ""
			if report.EDPELT != nil {
				edpelt = report.EDPELT.Verdict
			}
			if report.Verdict != test.verdict || edpelt != test.edpelt {
				t.Fatalf("verdict = %s, ED-PELT = %q, report = %+v", report.Verdict, edpelt, report)
			}
		})
	}
}

func TestCompareRejectsBadGroups(t *testing.T) {
	baseline := groups("old", 100, 100, 100)
	for name, change := range map[string]func(*Group){
		"invalid":         func(g *Group) { g.Valid = false },
		"other profile":   func(g *Group) { g.Profile = "other" },
		"other commit":    func(g *Group) { g.Commit = "other" },
		"NaN TPS":         func(g *Group) { g.TPS = math.NaN() },
		"duplicate group": func(g *Group) { g.ID = baseline[0].ID },
	} {
		candidate := groups("new", 100, 100, 100)
		change(&candidate[1])
		report, err := Compare(baseline, candidate, baseline, 10)
		if err != nil || report.Verdict != "invalid_experiment" {
			t.Errorf("%s: report = %+v, err = %v", name, report, err)
		}
	}
}
