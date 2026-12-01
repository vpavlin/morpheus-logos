#!/usr/bin/env bash
# Builds and runs the tests: the tunnel engine (C++17, OpenSSL 3, nlohmann/json) and, when Qt 6 is found with
# pkg-config, the Qt bridge integration tests (real sockets, fake P-node).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${TMPDIR:-/tmp}
c++ -std=c++17 -O1 -g -Wall -Wextra -Wno-deprecated-declarations -o "$out/mlb-tunnel-test" "$here/tunnel_test.cpp" -lcrypto -lz
"$out/mlb-tunnel-test"
if pkg-config --exists Qt6Core Qt6Network; then
  c++ -std=c++17 -O1 -g -fPIC -Wall -Wno-deprecated-declarations $(c++ -Wno-sfinae-incomplete -E -x c++ /dev/null >/dev/null 2>&1 && echo -Wno-sfinae-incomplete) -o "$out/mlb-bridge-test" "$here/bridge_test.cpp" \
      $(pkg-config --cflags --libs Qt6Core Qt6Network) -lcrypto -lz
  QT_QPA_PLATFORM=offscreen "$out/mlb-bridge-test"
else
  echo "(Qt 6 not found: skipping the bridge integration tests)"
fi
