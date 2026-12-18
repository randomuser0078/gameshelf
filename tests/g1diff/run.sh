#!/bin/sh
# g1diff: a game's recompiled functions through two code generators, run side by side and compared exactly (g1diff.py, harness.c).
# usage: tests/g1diff/run.sh GAME_DATA_DIR [VARIANT] [COUNT]   e.g. tests/g1diff/run.sh ~/Projects/s2r-builds/Ocarina_data same 3000
#   VARIANT same   today's generator on both sides: must report 0 differ (the harness is deterministic)
#           mutant one planted change per function: reports how many are caught, and of the missed how many were in reached code
# The game's .hints file is taken from beside its _data folder when there is one. Output goes to a temporary folder.
set -e
cd "$(dirname "$0")/../.."
D=${1:?game data folder (with exefs/)}; V=${2:-same}; N=${3:-3000}
H=$(dirname "$D")/$(basename "$D" _data).hints
O=$(mktemp -d)
python3 tests/g1diff/g1diff.py "$D/exefs" --hints "$H" --out "$O" --count "$N" --variant "$V"
echo "build and results kept in $O"
