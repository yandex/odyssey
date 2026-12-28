package analysis

import (
	"math"
	"math/rand"
	"reflect"
	"testing"
)

func TestEDPELT(t *testing.T) {
	for _, test := range []struct {
		name   string
		levels []float64
		want   []int
	}{
		{"constant", []float64{100, 100, 100}, []int{}},
		{"drop", []float64{100, 60}, []int{30}},
		{"rise", []float64{60, 100}, []int{30}},
		{"two changes", []float64{100, 60, 100}, []int{30, 60}},
	} {
		t.Run(test.name, func(t *testing.T) {
			values := []float64{}
			for _, level := range test.levels {
				for i := 0; i < 30; i++ {
					values = append(values, level)
				}
			}
			got, err := EDPELT(values, 5, 3*math.Log(float64(len(values))))
			if err != nil || !reflect.DeepEqual(got, test.want) {
				t.Fatalf("changes=%v err=%v, want %v", got, err, test.want)
			}
		})
	}
}

func TestEDPELTDistributionChange(t *testing.T) {
	values := make([]float64, 120)
	for i := range values {
		values[i] = 100 + float64(i%2)*2 - 1
	}
	penalty := 3 * math.Log(float64(len(values)))
	changes, err := EDPELT(values, 10, penalty)
	if err != nil || len(changes) != 0 {
		t.Fatalf("stable noise: changes=%v err=%v", changes, err)
	}
	for i := 60; i < len(values); i++ {
		values[i] = 100 + (float64(i%2)*2-1)*30
	}
	original := append([]float64(nil), values...)
	changes, err = EDPELT(values, 10, penalty)
	if err != nil || !reflect.DeepEqual(changes, []int{60}) {
		t.Fatalf("variance change: changes=%v err=%v", changes, err)
	}
	if !reflect.DeepEqual(values, original) {
		t.Fatal("input was modified")
	}
	changes, err = EDPELT(values, 10, 1e6)
	if err != nil || len(changes) != 0 {
		t.Fatalf("large penalty: changes=%v err=%v", changes, err)
	}
}

func TestEDPELTMatchesUnprunedSearch(t *testing.T) {
	random := rand.New(rand.NewSource(42))
	for trial := range 100 {
		values := make([]float64, 40)
		for i := range values {
			values[i] = float64(random.Intn(8))
		}
		minimum := 1 + trial%6
		penalty := float64(1 + trial%10)
		got, err := EDPELT(values, minimum, penalty)
		if err != nil {
			t.Fatal(err)
		}
		cost := empiricalCost(values)
		best := make([]float64, len(values)+1)
		best[0] = -penalty
		for end := 1; end <= len(values); end++ {
			best[end] = math.Inf(1)
			for start := 0; start <= end-minimum; start++ {
				best[end] = math.Min(best[end], best[start]+cost(start, end)+penalty)
			}
		}
		score, start := 0.0, 0
		for _, end := range append(append([]int{}, got...), len(values)) {
			if end-start < minimum {
				t.Fatalf("short segment: %v", got)
			}
			score += cost(start, end)
			start = end
		}
		score += float64(len(got)) * penalty
		if math.Abs(score-best[len(values)]) > 1e-8 {
			t.Fatalf("trial %d: pruned=%g full=%g", trial, score, best[len(values)])
		}
	}
}

func TestEDPELTInvalidInput(t *testing.T) {
	for _, test := range []struct {
		values  []float64
		minimum int
		penalty float64
	}{
		{nil, 1, 1}, {[]float64{1}, 0, 1}, {[]float64{1}, 2, 1},
		{[]float64{math.NaN()}, 1, 1}, {[]float64{math.Inf(1)}, 1, 1},
		{[]float64{1}, 1, 0}, {[]float64{1}, 1, math.NaN()}, {[]float64{1}, 1, math.Inf(1)},
	} {
		if _, err := EDPELT(test.values, test.minimum, test.penalty); err == nil {
			t.Fatalf("accepted %+v", test)
		}
	}
}

func TestEmpiricalCost(t *testing.T) {
	cost := empiricalCost([]float64{0, 1})
	want := -4 * math.Log(3) * (0.25*math.Log(0.25) + 0.75*math.Log(0.75))
	if got := cost(0, 2); math.Abs(got-want) > 1e-12 {
		t.Fatalf("cost=%g, want %g", got, want)
	}
}
