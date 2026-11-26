#!/usr/bin/env bash
# Builds and runs the tunnel engine tests (needs a C++17 compiler, OpenSSL 3 and nlohmann/json headers).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${TMPDIR:-/tmp}/mlb-tunnel-test
c++ -std=c++17 -O1 -g -Wall -Wextra -Wno-deprecated-declarations -o "$out" "$here/tunnel_test.cpp" -lcrypto
"$out"
