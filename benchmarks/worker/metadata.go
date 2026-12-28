package main

import (
	"crypto/sha256"
	"fmt"
	"os"
	"strings"

	"github.com/yandex/odyssey/benchmarks/worker/models"
)

func readRun(commit, stand, odysseyPath, postgresPath string) (models.BenchmarkRun, error) {
	if strings.TrimSpace(commit) == "" || strings.TrimSpace(stand) == "" {
		return models.BenchmarkRun{}, fmt.Errorf("commit-hash and stand are required")
	}
	odyssey, odysseyHash, err := readConfig(odysseyPath)
	if err != nil {
		return models.BenchmarkRun{}, fmt.Errorf("Odyssey configuration: %w", err)
	}
	postgres, postgresHash, err := readConfig(postgresPath)
	if err != nil {
		return models.BenchmarkRun{}, fmt.Errorf("PostgreSQL configuration: %w", err)
	}
	return models.BenchmarkRun{
		CommitHash:         &commit,
		StandID:            stand,
		OdysseyConfig:      odyssey,
		OdysseyConfigHash:  odysseyHash,
		PostgresConfig:     postgres,
		PostgresConfigHash: postgresHash,
	}, nil
}

func readConfig(path string) (string, string, error) {
	if path == "" {
		return "", "", fmt.Errorf("configuration file is required")
	}
	content, err := os.ReadFile(path)
	if err != nil {
		return "", "", err
	}
	text := string(content)
	if strings.TrimSpace(text) == "" {
		return "", "", fmt.Errorf("configuration file is empty")
	}
	return text, fmt.Sprintf("%x", sha256.Sum256(content)), nil
}
