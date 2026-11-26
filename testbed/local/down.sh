#!/usr/bin/env bash
# Stops the local testbed: whatever listens on the testbed ports (by pid, never by name pattern).
for port in 8545 3334 3335 8082 8083 3989 ${EXTRA_PORTS:-}; do
  for pid in $(ss -ltnpH "sport = :$port" 2>/dev/null | grep -o 'pid=[0-9]*' | cut -d= -f2 | sort -u); do
    echo "port $port: kill $pid"; kill "$pid" 2>/dev/null
  done
done
