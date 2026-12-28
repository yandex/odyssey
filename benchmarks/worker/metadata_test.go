package main

import (
	"crypto/sha256"
	"fmt"
	"os"
	"path/filepath"
	"testing"
)

func TestReadRun(t *testing.T) {
	path := filepath.Join(t.TempDir(), "config")
	content := "workers 4\n"
	if err := os.WriteFile(path, []byte(content), 0600); err != nil {
		t.Fatal(err)
	}
	run, err := readRun("abc123", "local", path, path)
	if err != nil {
		t.Fatal(err)
	}
	expected := fmt.Sprintf("%x", sha256.Sum256([]byte(content)))
	if run.StandID != "local" || *run.CommitHash != "abc123" || run.OdysseyConfig != content || run.PostgresConfig != content || run.OdysseyConfigHash != expected || run.PostgresConfigHash != expected {
		t.Fatalf("unexpected metadata: %+v", run)
	}
	for _, args := range [][4]string{{"", "local", path, path}, {"abc", "", path, path}, {"abc", "local", "", path}, {"abc", "local", path, "missing"}} {
		if _, err := readRun(args[0], args[1], args[2], args[3]); err == nil {
			t.Fatalf("accepted missing metadata: %v", args)
		}
	}
	if err := os.WriteFile(path, []byte(" \n"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, _, err := readConfig(path); err == nil {
		t.Fatal("accepted empty config")
	}
}

func TestParseAgents(t *testing.T) {
	agents, err := parseAgents("a:1, b:2")
	if err != nil || len(agents) != 2 || agents[0] != "a:1" || agents[1] != "b:2" {
		t.Fatalf("agents=%v err=%v", agents, err)
	}
	for _, list := range []string{"", "a:1,a:1", "a", "a:1,", ","} {
		if _, err := parseAgents(list); err == nil {
			t.Fatalf("accepted %q", list)
		}
	}
}
