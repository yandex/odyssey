package client

import (
	"context"
	"time"

	workerapi "github.com/yandex/odyssey/benchmarks/worker/api"
	"google.golang.org/grpc"
)

type RunRequest struct {
	Scenario     string
	Host         string
	Port         uint32
	DB           string
	User         string
	Clients      uint32
	Duration     uint32
	Progress     uint32
	PollInterval time.Duration
}

type RunResult struct {
	State           string
	ExitCode        int32
	Stdout          string
	Stderr          string
	Error           string
	StartedUnixNano int64
}

type LoadGenerator interface {
	Prepare(context.Context, *workerapi.PrepareRequest, ...grpc.CallOption) (*workerapi.PrepareResponse, error)
	Start(context.Context, *workerapi.StartRequest, ...grpc.CallOption) (*workerapi.StartResponse, error)
	Stop(context.Context, *workerapi.StopRequest, ...grpc.CallOption) (*workerapi.StopResponse, error)
	Status(context.Context, *workerapi.StatusRequest, ...grpc.CallOption) (*workerapi.StatusResponse, error)
}

func statusResult(response *workerapi.StatusResponse, startedUnixNano int64) RunResult {
	return RunResult{
		State:           response.GetState(),
		ExitCode:        response.GetExitCode(),
		Stdout:          response.GetStdout(),
		Stderr:          response.GetStderr(),
		Error:           response.GetError(),
		StartedUnixNano: startedUnixNano,
	}
}
