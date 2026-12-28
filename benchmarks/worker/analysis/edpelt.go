package analysis

import (
	"fmt"
	"math"
	"sort"
)

func EDPELT(values []float64, minSegment int, penalty float64) ([]int, error) {
	if minSegment < 1 || len(values) < minSegment {
		return nil, fmt.Errorf("at least minSegment observations are required, minSegment must be positive")
	}
	if penalty <= 0 || math.IsNaN(penalty) || math.IsInf(penalty, 0) {
		return nil, fmt.Errorf("penalty must be positive and finite")
	}
	for _, value := range values {
		if math.IsNaN(value) || math.IsInf(value, 0) {
			return nil, fmt.Errorf("observations must be finite")
		}
	}
	n := len(values)
	if n == 1 {
		return []int{}, nil
	}
	cost := empiricalCost(values)
	best := make([]float64, n+1)
	previous := make([]int, n+1)
	expires := make([]int, n+1)
	for i := 1; i <= n; i++ {
		best[i] = math.Inf(1)
	}
	best[0] = -penalty
	candidates := []int{}
	for end := minSegment; end <= n; end++ {
		start := end - minSegment
		if !math.IsInf(best[start], 1) {
			candidates = append(candidates, start)
		}
		kept := candidates[:0]
		for _, start := range candidates {
			if expires[start] != 0 && expires[start] <= end {
				continue
			}
			kept = append(kept, start)
			score := best[start] + cost(start, end) + penalty
			if score < best[end] {
				best[end], previous[end] = score, start
			}
		}
		candidates = kept
		for _, start := range candidates {
			if expires[start] == 0 && best[start]+cost(start, end) > best[end] {
				expires[start] = end + minSegment
			}
		}
	}
	changes := []int{}
	for start := previous[n]; start > 0; start = previous[start] {
		changes = append(changes, start)
	}
	sort.Ints(changes)
	return changes, nil
}

func empiricalCost(values []float64) func(int, int) float64 {
	n := len(values)
	quantiles := min(n, int(math.Ceil(4*math.Log(float64(n)))))
	sorted := append([]float64(nil), values...)
	sort.Float64s(sorted)
	scale := math.Log(2*float64(n) - 1)
	sums := make([][]float64, quantiles)
	for k := range sums {
		probability := 1 / (1 + math.Exp(-scale*(-1+float64(2*k+1)/float64(quantiles))))
		threshold := sorted[int(float64(n-1)*probability)]
		sums[k] = make([]float64, n+1)
		for i, value := range values {
			sums[k][i+1] = sums[k][i]
			if value < threshold {
				sums[k][i+1]++
			} else if value == threshold {
				sums[k][i+1] += 0.5
			}
		}
	}
	return func(start, end int) float64 {
		length := float64(end - start)
		cost := 0.0
		for _, sum := range sums {
			probability := (sum[end] - sum[start]) / length
			if probability > 0 && probability < 1 {
				cost -= length * (probability*math.Log(probability) + (1-probability)*math.Log1p(-probability))
			}
		}
		return 2 * scale * cost / float64(quantiles)
	}
}
