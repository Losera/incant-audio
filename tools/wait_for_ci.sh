#!/usr/bin/env bash
# Waits until CI is green on one commit. A release must not go out before that.
#
#   GH_REPO=owner/name tools/wait_for_ci.sh <commit> [minutes]
#
# Exit: 0 both jobs passed, 1 one of them failed, was cancelled, or never finished.
set -uo pipefail
commit="$1"; minutes="${2:-60}"
needed=(test build-host)   # the jobs in .github/workflows/test.yml
for (( minute = 0; ; minute++ )); do
  # Only GitHub Actions' own checks count: anyone who can write to the repository can add
  # one with any name. The newest run of a job is the one that decides.
  states="$(gh api "repos/$GH_REPO/commits/$commit/check-runs?per_page=100" --jq \
    '[.check_runs[] | select(.app.slug == "github-actions")] | group_by(.name)[] | max_by(.id) | "\(.name) \(.conclusion // "running")"')" \
    || states=""   # GitHub may be down for a moment
  waiting=""
  for job in "${needed[@]}"; do
    state="$(sed -n "s/^$job //p" <<< "$states")"
    case "$state" in
      success) ;;
      running|"") waiting+=" $job" ;;
      *) echo "CI is red on $commit: $job ended as $state. Nothing is released."; exit 1 ;;
    esac
  done
  [ -z "$waiting" ] && { echo "CI is green on $commit."; exit 0; }
  if (( minute >= minutes )); then
    echo "No green CI on $commit after $minutes minutes. Still missing:$waiting. Nothing is released."
    echo "CI runs on main and on pull requests, so tag a commit that is on main."
    exit 1
  fi
  sleep "${WAIT_SECONDS:-60}"
done
