#!/usr/bin/env bash
# Golden-output regression test: exports whole seasons with fixed inputs, plus
# what the export leaves out (app/regression_probe.cpp), and compares a checksum
# of every file with the recorded baseline.
#
#   tests/regression.sh            compare with the baseline (exit 1 on any change)
#   tests/regression.sh --update   record a new baseline (only after an intended change)
#
# Baselines are per platform and compiler: floating point and the standard
# library's random distributions differ between them, so do not compare across.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build/regression"
CXX="${CXX:-c++}"
KEY="$(uname -s)-$(uname -m)-$("$CXX" --version | head -1 | grep -qi clang && echo clang || echo gcc)$("$CXX" -dumpversion | cut -d. -f1)"
GOLDEN="$ROOT/tests/golden/$KEY.sha256"

MODE="${1:-check}"
case "$MODE" in check|--update) ;; *) echo "usage: $0 [--update]" >&2; exit 2 ;; esac
if [ "$MODE" = check ] && [ ! -f "$GOLDEN" ]; then
  echo "No baseline for $KEY. Run '$0 --update' on a commit you trust." >&2
  exit 2
fi

OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

echo "Building ($KEY)..."
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER="$CXX" >/dev/null
cmake --build "$BUILD" --target JojiGameExport JojiDraftRunner JojiRegressionProbe -j8 >/dev/null

run() { "$@" >"$OUT.log" 2>&1 || { cat "$OUT.log" >&2; rm -f "$OUT.log"; exit 1; }; rm -f "$OUT.log"; }

# 2026: original rosters. 2027: draft, ABS, IL. 2028: injuries and rain.
for season in 2026 2027 2028; do
  dir="$OUT/$season"
  draft=()
  if [ "$season" -ge 2027 ]; then
    draft=(--draft)
    run "$BUILD/JojiDraftRunner" --season "$season" --seed "$season" --rounds 7 --out-dir "$dir"
  fi
  echo "Season $season..."
  export_cmd=("$BUILD/JojiGameExport" --season "$season" ${draft[@]+"${draft[@]}"} --out-dir "$dir")
  # In two steps, as the daily job does, to cover resuming from the schedule log.
  run "${export_cmd[@]}" --incremental --through "$season-06-30"
  run "${export_cmd[@]}" --incremental --through "$season-12-31"
  if [ "$season" -ge 2027 ]; then
    run "${export_cmd[@]}" --previews --preview-date "$season-05-01" --preview-sims 50
    run "${export_cmd[@]}" --playoffs --through "$season-12-31"
  fi
done

echo "Probe..."
run "$BUILD/JojiRegressionProbe" "$OUT/probe"

(cd "$OUT" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256) >"$OUT.sums"
trap 'rm -rf "$OUT" "$OUT.sums"' EXIT
count="$(wc -l <"$OUT.sums" | tr -d ' ')"

if [ "$MODE" = --update ]; then
  mkdir -p "$(dirname "$GOLDEN")"
  cp "$OUT.sums" "$GOLDEN"
  echo "Recorded $count files in tests/golden/$KEY.sha256"
elif diff "$GOLDEN" "$OUT.sums" >"$OUT.sums.diff"; then
  rm -f "$OUT.sums.diff"
  echo "OK: $count files match the baseline."
else
  echo "FAIL: output differs from the baseline. First differences:" >&2
  grep '^[<>]' "$OUT.sums.diff" | awk '{print $3}' | LC_ALL=C sort -u >"$OUT.sums.files"
  head -10 "$OUT.sums.files" >&2
  echo "($(wc -l <"$OUT.sums.files" | tr -d ' ') files differ)" >&2
  rm -f "$OUT.sums.diff" "$OUT.sums.files"
  exit 1
fi
