package main

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"

	"github.com/google/uuid"
)

func createArtifactGroup(root string, groupID uuid.UUID, runIDs []uuid.UUID) (string, error) {
	if err := os.MkdirAll(root, 0700); err != nil {
		return "", err
	}

	groupDir := filepath.Join(root, groupID.String())
	if err := os.Mkdir(groupDir, 0700); err != nil {
		return "", err
	}
	for _, id := range runIDs {
		if err := os.Mkdir(filepath.Join(groupDir, id.String()), 0700); err != nil {
			return "", err
		}
	}
	return groupDir, nil
}

func writeRaw(groupDir string, runID uuid.UUID, stdout, stderr string) error {
	dir := filepath.Join(groupDir, runID.String())
	stdoutPath := filepath.Join(dir, "stdout.log")
	stderrPath := filepath.Join(dir, "stderr.log")
	fmt.Fprintf(os.Stderr, "raw output: %s\nraw output: %s\n", stdoutPath, stderrPath)
	stdoutErr := os.WriteFile(stdoutPath, []byte(stdout), 0600)
	stderrErr := os.WriteFile(stderrPath, []byte(stderr), 0600)
	if err := errors.Join(stdoutErr, stderrErr); err != nil {
		return fmt.Errorf("write raw output for run %s: %w", runID, err)
	}
	return nil
}
