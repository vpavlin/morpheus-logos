#!/usr/bin/env bash
# Render view/Main.qml offscreen with mock status fixtures (system Qt6 + the Logos design system from the nix store).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); out=${OUT:-/tmp/morpheus-view-harness}; mkdir -p "$out"
"$(pkg-config --variable=libexecdir Qt6Core)/moc" "$here/harness.cpp" -o "$here/harness.moc"
g++ -std=c++17 -fPIC -O1 $(pkg-config --cflags Qt6Quick Qt6Qml Qt6Gui Qt6Core) -I"$here" "$here/harness.cpp" -o "$out/harness" $(pkg-config --libs Qt6Quick Qt6Qml Qt6Gui Qt6Core) || exit 2
DS=${DS:-}
if [ -z "$DS" ]; then for d in /nix/store/*-logos-design-system-*/lib; do [ -f "$d/Logos/Theme/qmldir" ] && { DS="$d"; break; }; done; fi
QML_IMPORT_PATH="$DS" QT_QPA_PLATFORM=offscreen "$out/harness" "$here/../Main.qml" "$here/fixtures" "$out"
echo "screenshots: $out"
