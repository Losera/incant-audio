#!/usr/bin/env bash
# Plays back a file from "Report a problem" and says what goes wrong.
#
#   tools/replay_report.sh ~/Documents/"Incant Audio/Problem reports/problem ....json"
#
# A patch is a program, and a report may come from anyone, so it runs with no network,
# no keys, an empty home folder and a read-only disk (bubblewrap). Without bubblewrap it
# refuses: PLUGINFORGE_REPLAY_UNSANDBOXED=1 is for a report you made yourself.
#
# Exit: 0 nothing went wrong, 1 something did, 2 it could not run, 3 it crashed or hung.
set -uo pipefail
[ $# -eq 1 ] && [ -f "$1" ] || { echo "usage: tools/replay_report.sh <report.json>" >&2; exit 2; }
report="$(realpath -- "$1")"
bin="${PLUGINFORGE_REPLAY_BIN:+$(realpath -- "$PLUGINFORGE_REPLAY_BIN")}"
cd "$(dirname "${BASH_SOURCE[0]}")/.."
bin="${bin:-$(find host/build/OfflineRenderTest_artefacts -type f -name OfflineRenderTest 2>/dev/null | head -n1)}"
[ -x "$bin" ] || { echo "Build it first: cmake --build host/build --target OfflineRenderTest" >&2; exit 2; }
bin="$(realpath -- "$bin")"

asan=detect_leaks=0:exitcode=99   # its usual 1 would read as "something went wrong"
export ASAN_OPTIONS="$asan"
box=()
if [ "${PLUGINFORGE_REPLAY_UNSANDBOXED:-}" != 1 ]; then
  command -v bwrap >/dev/null || { echo "bubblewrap (bwrap) is not installed, so the patch would run unprotected. Stopped." >&2; exit 2; }
  # Only the system's folders, the program and the report: not the repo, nor any home.
  # The user namespace and --cap-drop matter when root runs this: root could otherwise
  # make the system's folders writable again.
  box=(bwrap --unshare-all --unshare-user --cap-drop ALL --die-with-parent --new-session --clearenv
       --setenv HOME /tmp --setenv PATH /usr/bin:/bin --setenv LANG C.UTF-8 --setenv ASAN_OPTIONS "$asan"
       --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib64 /lib64
       --ro-bind-try /etc/ld.so.cache /etc/ld.so.cache --ro-bind-try /etc/fonts /etc/fonts
       --proc /proc --dev /dev --tmpfs /tmp
       --ro-bind "$bin" /tmp/replay --ro-bind "$report" /tmp/report.json --chdir /tmp)
  # A sandbox that can't start must not read as a verdict on the patch.
  "${box[@]}" /usr/bin/true || { echo "The sandbox can't start here, so nothing was played." >&2; exit 2; }
  # An address-space limit can't be used: AddressSanitizer reserves terabytes.
  set -- /tmp/replay --replay /tmp/report.json
else
  set -- "$bin" --replay "$report"
fi

log="$(mktemp)"; trap 'rm -f "$log"' EXIT
timeout --kill-after=5 "${PLUGINFORGE_REPLAY_TIMEOUT:-300}" "${box[@]}" "$@" 2>&1 \
  | tr -d '\000-\010\013-\037\177' | tee "$log"   # a stranger's text must not steer the terminal
code=${PIPESTATUS[0]}
during="$(grep -a '^  trying: ' "$log" | tail -n1 | cut -c11-)"
# A patch can end the program itself, so an exit code counts only with its verdict. (One
# written to deceive could print that too. It would still be in the sandbox.)
case $code in
  0) grep -aqx 'Nothing went wrong here.' "$log" && exit 0 ;;&
  1) grep -aq '^It goes wrong here: ' "$log" && exit 1 ;;&
  2) grep -aq "^Can't read a report from " "$log" && exit 2 ;;&
  0|1|2) echo "  PROBLEM: it stopped without a verdict while: ${during:-starting}"; exit 3 ;;
  124|137) echo "  PROBLEM: it never finished. It hung while: ${during:-starting}"; exit 3 ;;
  *) echo "  PROBLEM: the plugin crashed (exit $code) while: ${during:-starting}"; exit 3 ;;
esac
