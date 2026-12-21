#!/usr/bin/env bash
#
# One end-to-end check that this checkout can actually run, cheap enough to sit at
# every session start. `deck routine` executes this if it is executable
# (bin/deck:102-104) and records its exit status as the session's `routine` event;
# deck never writes this file.
#
# WHY A COLLECTION FLOOR AND NOT A TEST RUN. `tools/check.sh fast` measures 136 s
# (2026-11-26) -- far too slow for session start, and it is the wrong question
# anyway. The failure this guards against is the one that actually happened: on
# 2026-11-25 the fast lane had been dead for a month because the llm/ -> host/llm/
# move left 22 collection errors masking ~379 tests, `tests/test_pitch_gate.py`
# among them -- the project's only semantic gate (issue #122). pytest reported
# FAILED, loudly, and nobody was looking.
#
# The silent version is worse and is what the floor catches: a suite that collects
# a fraction of itself and passes. 477 passing tests out of 994 reads as green.
# A short green report is the most dangerous output a check can produce
# (tools/status_digest.sh:19-22).
#
# NOT COVERED: whether any test PASSES. This proves the suite can be assembled,
# not that it is green -- that is tools/check.sh's job, by level. Keep it that way;
# an init.sh slow enough to be skipped is an init.sh that never runs.
set -uo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")" || exit 1

# Below this, something has collapsed rather than merely changed. 994 collected on
# 2026-11-26; the issue-#122 breakage collected 477. Raise it when the suite grows
# substantially -- it is a floor, not a target.
# PLUGINFORGE_COLLECT_FLOOR is a TEST SEAM, matching PLUGINFORGE_CI_RUNS_JSON and
# PLUGINFORGE_DECK_CONFIG. It exists so the floor can be seen failing; this is a
# report, not a gate an agent could profit from disabling.
FLOOR=${PLUGINFORGE_COLLECT_FLOOR:-900}

status=0
note() { printf '  %-5s %s\n' "$1" "$2"; }

echo "init.sh — can this checkout run?"

# ---- the toolchain the JIT and the oracle are pinned to --------------------
# Versions are deliberately NOT asserted here. CLAUDE.md's toolchain block is the
# place for that claim and tools/check_toolchain_doc.py is the thing that checks
# it; duplicating a version number in a third place is how the first two drifted.
for tool in python3 faust llvm-config cmake ninja; do
  if command -v "$tool" >/dev/null 2>&1; then
    note "ok" "$tool $(command -v "$tool")"
  else
    note "MISS" "$tool not on PATH"
    status=1
  fi
done

# ---- the suite can be assembled -------------------------------------------
out=$(python3 -m pytest tests/ --collect-only -q -p no:cacheprovider 2>&1)
rc=$?
collected=$(printf '%s\n' "$out" | sed -n 's/^\([0-9]\+\) tests\? collected.*/\1/p' | tail -1)
errors=$(printf '%s\n' "$out" | sed -n 's/.*[^0-9]\([0-9]\+\) errors\? during collection.*/\1/p' | tail -1)

if [ -n "${errors:-}" ] && [ "${errors:-0}" -gt 0 ]; then
  note "FAIL" "$errors collection error(s) — tests are being masked, not skipped"
  printf '%s\n' "$out" | grep '^ERROR' | head -8 | sed 's/^/        /'
  status=1
elif [ -z "${collected:-}" ]; then
  note "FAIL" "could not parse a collected count (pytest exit $rc)"
  printf '%s\n' "$out" | tail -5 | sed 's/^/        /'
  status=1
elif [ "$rc" -ne 0 ]; then
  note "FAIL" "pytest collection exited $rc despite reporting $collected tests"
  printf '%s\n' "$out" | tail -5 | sed 's/^/        /'
  status=1
elif [ "$collected" -lt "$FLOOR" ]; then
  note "FAIL" "$collected tests collected, floor is $FLOOR — the suite has shrunk"
  note "" "a lane that collects a fraction of itself still reports green"
  status=1
else
  note "ok" "$collected tests collected, 0 errors (floor $FLOOR)"
fi

# ---- deck's own two lanes still cover each other --------------------------
# Report-only by construction: no config (CI, an unadopted machine) exits 0.
if [ -f tools/check_deck_lanes.py ]; then
  if lanes=$(python3 tools/check_deck_lanes.py 2>&1); then
    printf '%s\n' "$lanes" | sed 's/^/  /'
  fi
fi

if [ "$status" -eq 0 ]; then
  echo "init.sh: ready"
else
  echo "init.sh: NOT READY — fix the above before trusting any lane's green"
fi
exit "$status"
