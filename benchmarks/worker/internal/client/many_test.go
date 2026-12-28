package client

import (
	"context"
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	workerapi "github.com/yandex/odyssey/benchmarks/worker/api"
	"google.golang.org/grpc"
)

type fakeGenerator struct {
	mu         sync.Mutex
	prepareErr error
	startErr   error
	statusErr  error
	exitCode   int32
	finishIn   int
	polls      int
	stopped    atomic.Bool
}

func (f *fakeGenerator) Prepare(context.Context, *workerapi.PrepareRequest, ...grpc.CallOption) (*workerapi.PrepareResponse, error) {
	if f.prepareErr != nil {
		return nil, f.prepareErr
	}
	return &workerapi.PrepareResponse{State: "prepared"}, nil
}

func (f *fakeGenerator) Start(context.Context, *workerapi.StartRequest, ...grpc.CallOption) (*workerapi.StartResponse, error) {
	if f.startErr != nil {
		return nil, f.startErr
	}
	return &workerapi.StartResponse{State: "running", StartedUnixNano: 1}, nil
}

func (f *fakeGenerator) Stop(context.Context, *workerapi.StopRequest, ...grpc.CallOption) (*workerapi.StopResponse, error) {
	f.stopped.Store(true)
	return &workerapi.StopResponse{State: "cancelled"}, nil
}

func (f *fakeGenerator) Status(context.Context, *workerapi.StatusRequest, ...grpc.CallOption) (*workerapi.StatusResponse, error) {
	if f.statusErr != nil {
		return nil, f.statusErr
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	f.polls++
	if f.stopped.Load() {
		return &workerapi.StatusResponse{State: "cancelled"}, nil
	}
	if f.polls < f.finishIn {
		return &workerapi.StatusResponse{State: "running"}, nil
	}
	return &workerapi.StatusResponse{State: "finished", ExitCode: f.exitCode, Stdout: "done", FinishedUnixNano: 2}, nil
}

func generators(fakes ...*fakeGenerator) []Generator {
	result := make([]Generator, len(fakes))
	for i, fake := range fakes {
		result[i] = Generator{Address: string(rune('a' + i)), RunID: string(rune('A' + i)), Client: fake}
	}
	return result
}

var request = RunRequest{Scenario: "pgbench", Host: "h", Port: 1, DB: "d", User: "u", Clients: 1, Duration: 1, Progress: 1, PollInterval: time.Millisecond}

func TestRunManySuccess(t *testing.T) {
	first, second := &fakeGenerator{finishIn: 1}, &fakeGenerator{finishIn: 3}
	results, err := RunMany(context.Background(), generators(first, second), request)
	if err != nil {
		t.Fatal(err)
	}
	if len(results) != 2 || results[0].Address != "a" || results[1].Address != "b" || results[0].RunID != "A" || results[1].RunID != "B" {
		t.Fatalf("unexpected results: %+v", results)
	}
	for _, result := range results {
		if result.Err != nil || result.Result.State != "finished" || result.Result.Stdout != "done" || result.Result.StartedUnixNano != 1 {
			t.Fatalf("unexpected result: %+v", result)
		}
	}
	if first.stopped.Load() || second.stopped.Load() {
		t.Fatal("successful generators must not be stopped")
	}
}

func TestRunManyPrepareFailureStopsPrepared(t *testing.T) {
	first, second := &fakeGenerator{}, &fakeGenerator{prepareErr: errors.New("busy")}
	results, err := RunMany(context.Background(), generators(first, second), request)
	if err == nil || results != nil {
		t.Fatalf("expected prepare error, got %v %v", err, results)
	}
	if !first.stopped.Load() || second.stopped.Load() {
		t.Fatalf("stopped: first=%v second=%v", first.stopped.Load(), second.stopped.Load())
	}
}

func TestRunManyStartFailureStopsAll(t *testing.T) {
	first, second := &fakeGenerator{finishIn: 1000}, &fakeGenerator{startErr: errors.New("down")}
	results, err := RunMany(context.Background(), generators(first, second), request)
	if err == nil || len(results) != 2 || results[1].Err == nil {
		t.Fatalf("expected start error, got %v %+v", err, results)
	}
	if !first.stopped.Load() || !second.stopped.Load() {
		t.Fatal("all generators must be stopped")
	}
}

func TestRunManyExitCodeStopsOthers(t *testing.T) {
	first, second := &fakeGenerator{finishIn: 1000}, &fakeGenerator{finishIn: 1, exitCode: 2}
	results, err := RunMany(context.Background(), generators(first, second), request)
	if err == nil {
		t.Fatalf("expected cancellation error, got %+v", results)
	}
	if results[1].Err != nil || results[1].Result.ExitCode != 2 || !first.stopped.Load() {
		t.Fatalf("unexpected results: %+v", results)
	}
}

func TestRunManyContextCancelStopsAll(t *testing.T) {
	first, second := &fakeGenerator{finishIn: 1000}, &fakeGenerator{finishIn: 1000}
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Millisecond)
	defer cancel()
	_, err := RunMany(ctx, generators(first, second), request)
	if !errors.Is(err, context.DeadlineExceeded) || !first.stopped.Load() || !second.stopped.Load() {
		t.Fatalf("err=%v first=%v second=%v", err, first.stopped.Load(), second.stopped.Load())
	}
}

func TestRunManyRejectsEmptyAndInvalid(t *testing.T) {
	if _, err := RunMany(context.Background(), nil, request); err == nil {
		t.Fatal("accepted empty generators")
	}
	if _, err := RunMany(context.Background(), []Generator{{Address: "a", RunID: ""}}, request); err == nil {
		t.Fatal("accepted generator without run id and client")
	}
}
