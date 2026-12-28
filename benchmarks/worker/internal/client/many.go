package client

import (
	"context"
	"errors"
	"fmt"
	"os"
	"sync"
	"time"

	workerapi "github.com/yandex/odyssey/benchmarks/worker/api"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
)

type Generator struct {
	Address string
	RunID   string
	Client  LoadGenerator
}

type GeneratorResult struct {
	Address string
	RunID   string
	Result  RunResult
	Err     error
}

func RunMany(ctx context.Context, generators []Generator, request RunRequest) ([]GeneratorResult, error) {
	if len(generators) == 0 {
		return nil, fmt.Errorf("at least one load generator is required")
	}
	for _, generator := range generators {
		if generator.Client == nil || generator.RunID == "" || generator.Address == "" {
			return nil, fmt.Errorf("load generator address, run id and client are required")
		}
	}
	if request.PollInterval <= 0 {
		request.PollInterval = 100 * time.Millisecond
	}
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}

	prepared := make([]Generator, 0, len(generators))
	for _, generator := range generators {
		response, err := generator.Client.Prepare(ctx, prepareRequest(generator.RunID, request))
		if err == nil && response.GetState() != "prepared" {
			err = fmt.Errorf("unexpected state %q", response.GetState())
		}
		if err != nil {
			stopAll(prepared)
			return nil, fmt.Errorf("prepare workload on %s: %w", generator.Address, err)
		}
		prepared = append(prepared, generator)
	}

	runCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	results := make([]GeneratorResult, len(generators))
	var wait sync.WaitGroup
	for i, generator := range generators {
		wait.Add(1)
		go func() {
			defer wait.Done()
			result, err := runStarted(runCtx, generator, request.PollInterval)
			results[i] = GeneratorResult{Address: generator.Address, RunID: generator.RunID, Result: result, Err: err}
			if err != nil || result.ExitCode != 0 || result.State != "finished" {
				cancel()
			}
		}()
	}
	wait.Wait()

	var failed []error
	for _, result := range results {
		if result.Err != nil {
			failed = append(failed, fmt.Errorf("%s: %w", result.Address, result.Err))
		}
	}
	return results, errors.Join(failed...)
}

func CheckReachable(ctx context.Context, generator Generator) error {
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	_, err := generator.Client.Status(ctx, &workerapi.StatusRequest{RunId: "readiness-check"})
	if err == nil || status.Code(err) == codes.Unknown {
		return nil
	}
	return fmt.Errorf("load generator %s is unavailable: %w", generator.Address, err)
}

func runStarted(ctx context.Context, generator Generator, poll time.Duration) (RunResult, error) {
	startResponse, err := generator.Client.Start(ctx, &workerapi.StartRequest{RunId: generator.RunID})
	if err != nil {
		stopAll([]Generator{generator})
		return RunResult{}, fmt.Errorf("start workload: %w", err)
	}
	ticker := time.NewTicker(poll)
	defer ticker.Stop()
	statusRequest := &workerapi.StatusRequest{RunId: generator.RunID}
	for {
		statusCtx, cancelStatus := context.WithTimeout(ctx, poll+5*time.Second)
		statusResponse, err := generator.Client.Status(statusCtx, statusRequest)
		cancelStatus()
		if err != nil {
			stopAll([]Generator{generator})
			if ctx.Err() != nil {
				return RunResult{}, ctx.Err()
			}
			return RunResult{}, fmt.Errorf("get workload status: %w", err)
		}
		if statusResponse.GetState() == "finished" || statusResponse.GetState() == "cancelled" {
			return statusResult(statusResponse, startResponse.GetStartedUnixNano()), nil
		}
		select {
		case <-ctx.Done():
			stopAll([]Generator{generator})
			return RunResult{}, ctx.Err()
		case <-ticker.C:
		}
	}
}

func stopAll(generators []Generator) {
	for _, generator := range generators {
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		if _, err := generator.Client.Stop(ctx, &workerapi.StopRequest{RunId: generator.RunID}); err != nil {
			fmt.Fprintf(os.Stderr, "stop workload on %s: %v\n", generator.Address, err)
		}
		cancel()
	}
}

func prepareRequest(runID string, request RunRequest) *workerapi.PrepareRequest {
	return &workerapi.PrepareRequest{
		RunId:    runID,
		Scenario: request.Scenario,
		Host:     request.Host,
		Port:     request.Port,
		Db:       request.DB,
		User:     request.User,
		Clients:  request.Clients,
		Duration: request.Duration,
		Progress: request.Progress,
	}
}
