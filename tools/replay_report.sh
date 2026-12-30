#!/usr/bin/env bash
# Plays back a file from "Report a problem" and says what goes wrong.
#
#   tools/replay_report.sh "~/Documents/Incant Audio/Problem reports/problem ....json"
#
# A patch is a program, and a report may come from anyone, so it runs with no network,
# no keys, an empty home folder and a read-only disk (bubblewrap). Without bubblewrap it
# refuses: PLUGINFORGE_REPLAY_UNSANDBOXED=1 is for a report you made yourself.
#
# Exit: 0 nothing went wrong, 1 something did, 2 it could not run, 3 it crashed or hung.
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
[ $# -eq 1 ] && [ -f "$1" ] || { echo "usage: tools/replay_report.sh <report.json>" >&2; exit 2; }
report="$(realpath -- "$1")"
bin="${PLUGINFORGE_REPLAY_BIN:-$(find host/build/OfflineRenderTest_artefacts -type f -name OfflineRenderTest 2>/dev/null | head -n1)}"
[ -x "$bin" ] || { echo "Build it first: cmake --build host/build --target OfflineRenderTest" >&2; exit 2; }
bin="$(realpath -- "$bin")"

asan=detect_leaks=0:exitcode=99   # its usual 1 would read as "something went wrong"
export ASAN_OPTIONS="$asan"
box=()
if [ "${PLUGINFORGE_REPLAY_UNSANDBOXED:-}" != 1 ]; then
  command -v bwrap >/dev/null || { echo "bubblewrap (bwrap) is not installed, so the patch would run unprotected. Stopped." >&2; exit 2; }
  # Only the system's folders, the program and the report: not the repo, nor any home.
  box=(bwrap --unshare-all --die-with-parent --new-session --clearenv
       --setenv HOME /tmp --setenv PATH /usr/bin:/bin --setenv LANG C.UTF-8 --setenv ASAN_OPTIONS "$asan"
       --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib64 /lib64
       --ro-bind-try /etc/ld.so.cache /etc/ld.so.cache --ro-bind-try /etc/fonts /etc/fonts
       --proc /proc --dev /dev --tmpfs /tmp
       --ro-bind "$bin" /tmp/replay --ro-bind "$report" /tmp/report.json --chdir /tmp)
  # An address-space limit can't be used: AddressSanitizer reserves terabytes.
  set -- /tmp/replay --replay /tmp/report.json
else
  set -- "$bin" --replay "$report"
fi

log="$(mktemp)"; trap 'rm -f "$log"' EXIT
timeout --kill-after=5 "${PLUGINFORGE_REPLAY_TIMEOUT:-300}" "${box[@]}" "$@" 2>&1 | tee "$log"
code=${PIPESTATUS[0]}
during="$(grep -a '^  trying: ' "$log" | tail -n1 | cut -c11-)"
case $code in
  0|1|2) exit $code ;;
  124|137) echo "  PROBLEM: it never finished. It hung while: ${during:-starting}"; exit 3 ;;
  *) echo "  PROBLEM: the plugin crashed (exit $code) while: ${during:-starting}"; exit 3 ;;
esac
