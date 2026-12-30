#!/usr/bin/env bash
# Waits until CI is green for one commit on main. A release must not go out before that.
#
#   GH_REPO=owner/name tools/wait_for_ci.sh <commit> [minutes]
#
# Exit: 0 both jobs passed, 1 one of them didn't, or no such run finished in time.
set -uo pipefail
commit="$1"; minutes="${2:-60}"
needed=(test build-host)   # the jobs in .github/workflows/test.yml

# Only the run that main itself got. A pull request's run is listed under the same commit,
# but it tested that commit merged with main, which is not what would be released.
newest_run() {
  gh api "repos/$GH_REPO/actions/workflows/test.yml/runs?head_sha=$commit&event=push&branch=main&per_page=1" \
    --jq '.workflow_runs[0] // empty | "\(.id) \(.status)"'
}
jobs_of() {
  gh api "repos/$GH_REPO/actions/runs/$1/jobs?filter=latest&per_page=100" --jq '.jobs[] | "\(.name) \(.conclusion)"'
}

for (( minute = 0; ; minute++ )); do
  # GitHub may be down for a moment, so an error is a reason to look again.
  if read -r run status <<< "$(newest_run)" && [ "${status:-}" = completed ] && jobs="$(jobs_of "$run")" && [ -n "$jobs" ]; then
    for job in "${needed[@]}"; do
      if ! grep -qx "$job success" <<< "$jobs"; then
        echo "CI is not green on $commit: $job ended as $(sed -n "s/^$job //p" <<< "$jobs" | grep . || echo missing)."
        echo "Nothing is released. Run that job again on main, then this one."
        exit 1
      fi
    done
    echo "CI is green on $commit."
    exit 0
  fi
  if (( minute >= minutes )); then
    echo "No finished CI run of main on $commit after $minutes minutes. Nothing is released."
    echo "A release has to be a commit that was pushed to main."
    exit 1
  fi
  sleep "${WAIT_SECONDS:-60}"
done
