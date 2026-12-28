#!/usr/bin/env bash
# Diffs the golden dump of the working tree against the one of <base-ref>
# (default HEAD), both built and run now, so wall-clock views agree.
# Usage: Tests/golden.sh [base-ref] [extra input files...]
# A base older than the dump target builds from its OWN sources with the
# target added; the working tree's dump program must still compile there
# (a base without a query it calls fails to build - pick a later base).
set -euo pipefail
CORE="$(cd "$(dirname "$0")/.." && pwd)"
BASE="${1:-HEAD}"; shift || true
CM="${CMAKE:-$(find "$HOME/.local/share/JetBrains/Toolbox/apps/clion" -path "*/cmake/linux/x64/bin" | head -1)/cmake}"
OUT=/tmp/nf_golden
WT="$OUT/base-src"
mkdir -p "$OUT"

build() {   # <src dir> <build dir>
    "$CM" -S "$1" -B "$2" -DCMAKE_BUILD_TYPE=Debug >/dev/null
    "$CM" --build "$2" -j4 --target NF_Tx_Core_GoldenDump >/dev/null
}

rm -rf "$WT"; git -C "$CORE" worktree prune
git -C "$CORE" worktree add --detach "$WT" "$BASE" >/dev/null 2>&1
# A failed build or run must not leave the worktree registered.
trap 'git -C "$CORE" worktree remove --force "$WT" >/dev/null 2>&1 || true' EXIT
# The base may predate the dump target: run the working tree's dump source
# there. Its own CMakeLists stays (the working tree's names files a base
# before a source split lacks); only the target is appended.
cp "$CORE/Tests/golden_dump.cpp" "$WT/Tests/golden_dump.cpp"
if ! grep -q NF_Tx_Core_GoldenDump "$WT/CMakeLists.txt"; then
    if ! grep -q 'add_library(NF_Tx_Core_core' "$WT/CMakeLists.txt"; then
        echo "golden: base $BASE has no NF_Tx_Core_core library to dump" >&2
        exit 2
    fi
    cat >> "$WT/CMakeLists.txt" <<'CMAKE'
add_executable(NF_Tx_Core_GoldenDump Tests/golden_dump.cpp library.cpp)
target_link_libraries(NF_Tx_Core_GoldenDump PRIVATE NF_Tx_Core_core)
target_compile_definitions(NF_Tx_Core_GoldenDump PRIVATE
    NF_TX_CORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")
CMAKE
fi
side() {    # <base|head> <src dir> [files...]
    build "$2" "$OUT/$1-build"
    NF_GOLDEN_WORK="$OUT/$1-work" "$OUT/$1-build/NF_Tx_Core_GoldenDump" "${@:3}" > "$OUT/$1.txt" 2>/dev/null
    rm -rf "$OUT/$1-work"
}
# Side by side; a failure of either ends the run before anything is compared.
rm -f "$OUT/base.txt" "$OUT/head.txt"
side base "$WT" "$@" & BASE_PID=$!
side head "$CORE" "$@" & HEAD_PID=$!
wait "$BASE_PID" || { wait "$HEAD_PID" || true; echo "golden: the base failed to build or run" >&2; exit 2; }
wait "$HEAD_PID" || { echo "golden: the working tree failed to build or run" >&2; exit 2; }
# Both sides failing alike compares equal: name what the dump did not reach.
awk '/^######## /{f=$2} /^init: FAILED/{print "golden: not imported, so not compared: " f}' "$OUT/head.txt"
for verb in $(sed -n 's/^ *{"\([A-Z0-9]*\)", {&Queries::.*/\1/p' "$CORE/DataHolderQueries.cpp"); do
    grep -aqE "^--- Q $verb(;.*)? \([1-9][0-9]*\)$" "$OUT/head.txt" || echo "golden: no answer from $verb"
done
echo "base $(git -C "$CORE" rev-parse --short "$BASE"): $(wc -l < "$OUT/base.txt") lines"
if diff -u "$OUT/base.txt" "$OUT/head.txt" > "$OUT/golden.diff"; then
    echo "golden: identical"
else
    echo "golden: DIFFERS ($(grep -c '^[-+][^-+]' "$OUT/golden.diff") changed lines) - $OUT/golden.diff"
    exit 1
fi
