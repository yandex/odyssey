package main

import (
	"context"
	"fmt"
	"net"
	"strconv"

	"github.com/jackc/pgx/v5"
)

var pgbenchTables = []string{"pgbench_accounts", "pgbench_branches", "pgbench_tellers", "pgbench_history"}

func checkTarget(ctx context.Context, host string, port uint, db, user string) error {
	url := fmt.Sprintf("postgres://%s@%s/%s?sslmode=disable&connect_timeout=5", user, net.JoinHostPort(host, strconv.FormatUint(uint64(port), 10)), db)
	conn, err := pgx.Connect(ctx, url)
	if err != nil {
		return fmt.Errorf("connect to %s:%d/%s as %s: %w", host, port, db, user, err)
	}
	defer conn.Close(ctx)
	var missing []string
	if err := conn.QueryRow(ctx, `SELECT coalesce(array_agg(name), '{}') FROM unnest($1::text[]) AS name
WHERE to_regclass(name) IS NULL`, pgbenchTables).Scan(&missing); err != nil {
		return fmt.Errorf("check pgbench tables: %w", err)
	}
	if len(missing) > 0 {
		return fmt.Errorf("database %s is not initialized by pgbench -i, missing tables: %v", db, missing)
	}
	return nil
}
