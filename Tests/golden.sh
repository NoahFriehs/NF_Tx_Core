#!/usr/bin/env bash
# Diffs the golden dump of the working tree against the one of <base-ref>
# (default HEAD), both built and run now, so wall-clock views agree.
# Usage: Tests/golden.sh [base-ref] [extra input files...]
set -euo pipefail
CORE="$(cd "$(dirname "$0")/.." && pwd)"
BASE="${1:-HEAD}"; shift || true
CM="${CMAKE:-$(find "$HOME/.local/share/JetBrains/Toolbox/apps/clion" -path "*/cmake/linux/x64/bin" | head -1)/cmake}"
OUT=/tmp/nf_golden
WT="$OUT/base-src"
mkdir -p "$OUT"

build() {   # <src dir> <build dir>
    "$CM" -S "$1" -B "$2" -DCMAKE_BUILD_TYPE=Debug >/dev/null
    "$CM" --build "$2" -j8 --target NF_Tx_Core_GoldenDump >/dev/null
}

rm -rf "$WT"; git -C "$CORE" worktree prune
git -C "$CORE" worktree add --detach "$WT" "$BASE" >/dev/null 2>&1
# The base may predate the dump target: run the working tree's dump source there.
cp "$CORE/Tests/golden_dump.cpp" "$WT/Tests/golden_dump.cpp"
grep -q NF_Tx_Core_GoldenDump "$WT/CMakeLists.txt" || cp "$CORE/CMakeLists.txt" "$WT/CMakeLists.txt"
build "$WT" "$OUT/base-build"
build "$CORE" "$OUT/head-build"
"$OUT/base-build/NF_Tx_Core_GoldenDump" "$@" > "$OUT/base.txt" 2>/dev/null
"$OUT/head-build/NF_Tx_Core_GoldenDump" "$@" > "$OUT/head.txt" 2>/dev/null
git -C "$CORE" worktree remove --force "$WT"
echo "base $(git -C "$CORE" rev-parse --short "$BASE"): $(wc -l < "$OUT/base.txt") lines"
if diff -u "$OUT/base.txt" "$OUT/head.txt" > "$OUT/golden.diff"; then
    echo "golden: identical"
else
    echo "golden: DIFFERS ($(grep -c '^[-+][^-+]' "$OUT/golden.diff") changed lines) - $OUT/golden.diff"
    exit 1
fi
