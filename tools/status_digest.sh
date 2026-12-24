#!/usr/bin/env bash
#
# Print the session-start digest: the actionable half of STATUS.md, plus live
# repo state, in about a fifth of the tokens of reading the file.
#
# WHY THIS EXISTS
#   CLAUDE.md told every session to read STATUS.md in full. That file is ~3,400
#   tokens and 57% of it is the "Works — and how we know" evidence archive, which
#   answers questions nobody asks at session start. This prints what is open:
#   Broken, Assumed, Next three, Waiting on you — and computes the rest instead
#   of recalling it.
#
#   It replaces `attention-report`, deleted 2026-07-27. That skill read
#   CLAUDE.md's "Current status" section (deleted 2026-07-25) and
#   docs/collaboration_log.md (retired in COLLABORATION.md §5, deleted) and said
#   nothing when both came back empty. Silence on a missing input is the exact
#   defect this project keeps rediscovering.
#
# SO: THIS SCRIPT FAILS LOUD
#   Every section it cannot find is reported as a MISSING line and the script
#   exits 1. A digest that quietly shrinks when STATUS.md is restructured would
#   be worse than no digest, because a short report reads like good news.
#
# THE CI SECTION (added 2026-07-28)
#   Every control in this project watched the code; none watched whether the
#   remote gate had reported. On 2026-07-28 CI had been red on four consecutive
#   pushes — since 2026-07-26 — while STATUS.md's Broken list held one item that
#   was not that, and this digest said nothing at all. Local `check.sh full`
#   passes on the same tests because a dev session supplies what a headless
#   runner does not, so the ladder said green and only the unread half said red.
#
#   That is the same failure class as the dead hooks and the 17-commits-behind
#   CI, one level up: not a control that was wrong, a control that reported to
#   nobody. So this section never prints nothing. Red prints a banner, green-on-
#   an-older-commit prints a banner, and "could not tell" prints a banner naming
#   why and what to run by hand.
#
# WHAT IT DOES NOT DO
#   It does not verify a single claim in STATUS.md. Everything under "Broken" and
#   "Assumed" is what the last writer asserted, not what is true today. The
#   staleness banner is the only cross-check, and it compares dates, not facts.
#
#   It does not re-run CI, and it trusts `gh` about what CI concluded. A green
#   run means the runner was happy with that commit, not that HEAD is good — read
#   the `commit` line, which says how far behind HEAD the tested commit is.
#
#   An unknown CI status does NOT exit non-zero. A non-zero exit here means
#   "STATUS.md no longer has the shape this script reads, go read it directly",
#   and overloading it with "you aren't logged into gh" would make the real
#   signal ignorable on any machine without the CLI. Unknown is loud, not fatal.
#
# USAGE
#   tools/status_digest.sh          # the digest
#   Consumed by .claude/skills/orient/SKILL.md via !`...` injection.
#
#   PLUGINFORGE_CI_RUNS_JSON  — test seam. When set, it is used verbatim in place
#   of invoking `gh run list`, so tests/test_control_wiring.py can drive the red,
#   stale-green and malformed cases without a network. Production never sets it.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "### Repo state"
echo '```'
echo "HEAD      $(git log -1 --format='%h %ad %s' --date=short 2>/dev/null || echo 'not a git repo')"
echo "branch    $(git rev-parse --abbrev-ref HEAD 2>/dev/null || echo '?')"
UNPUSHED=$(git rev-list --count '@{upstream}..HEAD' 2>/dev/null || echo "no-upstream")
echo "unpushed  ${UNPUSHED} commit(s) ahead of origin"
DIRTY=$(git status --short 2>/dev/null | wc -l)
echo "dirty     ${DIRTY} path(s) with uncommitted changes"
if [[ "$DIRTY" != "0" ]]; then
  git status --short 2>/dev/null | head -15 | sed 's/^/          /'
fi
echo '```'
echo

# ------------------------------------------------------------------------- CI
# Deliberately a separate interpreter from the STATUS.md block below: a failure
# to reach GitHub must not be able to swallow the sections that come after it,
# and neither block's exit code should depend on the other's inputs.
python3 - <<'PY'
import json, os, shutil, subprocess, sys

GOOD = {"success", "skipped", "neutral"}
FIELDS = "databaseId,status,conclusion,headSha,createdAt,workflowName,event,url"


def git(*args: str) -> str:
    try:
        p = subprocess.run(["git", *args], capture_output=True, text=True, timeout=10)
    except Exception:
        return ""
    return p.stdout.strip() if p.returncode == 0 else ""


BRANCH = git("rev-parse", "--abbrev-ref", "HEAD") or "?"
HEAD = git("rev-parse", "HEAD")


def unknown(why: str, how: str) -> None:
    """The one thing this section must never do is stay quiet. Say why, and how to check."""
    print(f"### CI — UNKNOWN on `{BRANCH}`")
    print()
    print("> **CI STATUS UNKNOWN.** Nothing else in this digest looks at the remote gate,")
    print("> so treat the build as unverified this session rather than as passing.")
    print(f"> Reason: {why}.")
    print(f"> Check by hand: {how}")
    print()


def load_runs() -> list[dict] | None:
    seam = os.environ.get("PLUGINFORGE_CI_RUNS_JSON")
    manual = f"`gh run list --branch {BRANCH}`"
    if seam is not None:
        raw = seam
    elif shutil.which("gh") is None:
        unknown("`gh` is not on PATH", "open the repository's Actions tab in a browser")
        return None
    else:
        try:
            p = subprocess.run(
                ["gh", "run", "list", "--branch", BRANCH, "--limit", "15", "--json", FIELDS],
                capture_output=True, text=True, timeout=20,
            )
        except subprocess.TimeoutExpired:
            unknown("`gh run list` did not answer within 20s", manual)
            return None
        except Exception as exc:
            unknown(f"`gh run list` could not be invoked ({type(exc).__name__})", manual)
            return None
        if p.returncode != 0:
            first = next((ln for ln in p.stderr.splitlines() if ln.strip()), "no stderr")
            unknown(f"`gh run list` exited {p.returncode}: {first.strip()[:110]}", manual)
            return None
        raw = p.stdout

    try:
        runs = json.loads(raw)
        if not isinstance(runs, list):
            raise ValueError(f"expected a list of runs, got {type(runs).__name__}")
    except Exception as exc:
        unknown(f"could not parse the run list ({exc})", manual)
        return None
    if not runs:
        unknown(f"no workflow runs found for branch `{BRANCH}`", manual)
        return None
    return runs


def commit_line(sha: str) -> tuple[str, int | None]:
    """Describe the tested commit relative to HEAD. Returns (text, commits_behind)."""
    short = (sha or "?")[:7]
    if sha and HEAD and sha == HEAD:
        return f"{short} = HEAD", 0
    if sha:
        # Report distance along the branch's integration history.  Plain
        # rev-list counts every commit brought in by merges, so HEAD~3 can be
        # reported as six commits behind after two merged side branches.
        n = git("rev-list", "--first-parent", "--count", f"{sha}..HEAD")
        if n.isdigit():
            return f"{short} — HEAD is {n} commit(s) ahead of it", int(n)
    return f"{short} — not present locally, distance from HEAD unknown", None


runs = load_runs()
if runs is None:
    sys.exit(0)

latest = next((r for r in runs if r.get("status") == "completed"), None)
in_flight = [r for r in runs if r.get("status") != "completed"]

# Consecutive non-success, newest first. In-flight runs are skipped, not counted:
# a queued run is not yet evidence of anything.
streak = 0
for r in runs:
    if r.get("status") != "completed":
        continue
    if (r.get("conclusion") or "") in GOOD:
        break
    streak += 1

workflow = (latest or runs[0]).get("workflowName") or "workflow"
print(f"### CI — {workflow} on `{BRANCH}`")
print("```")

if latest is None:
    print(f"status    IN PROGRESS — {len(in_flight)} run(s) queued, none completed yet")
    print("```")
    print()
    print(f"> **CI has not concluded on `{BRANCH}` yet.** The most recent push is still")
    print("> being tested, so no run in this window is evidence either way.")
    print()
    sys.exit(0)

conclusion = (latest.get("conclusion") or "unknown").upper()
when = (latest.get("createdAt") or "?").replace("T", " ").replace("Z", "Z")
text, behind = commit_line(latest.get("headSha") or "")

print(f"status    {conclusion}" + (f" — {streak} consecutive" if streak > 1 else ""))
print(f"run       {latest.get('databaseId', '?')}  {when}")
print(f"commit    {text}")
if in_flight:
    print(f"also      {len(in_flight)} run(s) still in progress")
print("```")
print()

if (latest.get("conclusion") or "") not in GOOD:
    nth = f"The last {streak} runs on" if streak > 1 else "The last run on"
    where = "at HEAD" if behind == 0 else "on an earlier commit"
    print(f"> **CI IS RED.** {nth} `{BRANCH}` concluded *{conclusion.lower()}*, most recently")
    print(f"> {where}. A green `tools/check.sh` does not contradict this: the ladder runs a")
    print("> SMALLER set than CI does (PF-029). Read the failure before trusting the Broken")
    print("> list below to be complete:")
    print(f"> `gh run view {latest.get('databaseId', '?')} --log-failed`")
    print()
elif behind is None or behind > 0:
    n = "an unknown number of" if behind is None else str(behind)
    print(f"> **CI is green on a commit that is not HEAD.** {n} commit(s) have landed since")
    print("> the last tested one, and nothing has run against them. Green here is evidence")
    print("> about that commit, not about the tree you are working in.")
    print()
PY

# ------------------------------------------------------------------ TOOLCHAIN DOC
# Added 2026-11-02. CLAUDE.md's "The machine this is built on" block promises
# "every number here is read from the installed tool, not recalled" -- and has
# broken that promise three times (07-30 four upgrades behind; re-read by hand
# 09-07; stale on SIX of eight axes on 11-02). Re-reading it by hand has failed
# as a control, so the comparison runs here instead, where /orient surfaces it
# every session -- the same placement and the same reason as the CI banner.
#
# Quiet when clean: this prints only when an axis has actually drifted, because
# an always-on line for a usually-correct block is noise that trains the reader
# to skip the whole section. Deliberately NOT a check.sh gate -- see that
# script's docstring for why a rolling-release box plus a CI container makes a
# gate wrong in both directions.
#
# Its own failure is reported, never silent (the rule this digest's header states).
python3 - <<'PY'
import subprocess, sys

try:
    p = subprocess.run(
        [sys.executable, "tools/check_toolchain_doc.py", "--quiet-when-clean"],
        capture_output=True, text=True, timeout=60,
    )
    out = (p.stdout or "").strip()
    # The checker exits 0 for both "agrees" and "drifted". Anything else, or any
    # stderr, means it did not finish comparing, which must not read as agreement.
    err = (p.stderr or "").strip()
    if p.returncode != 0 or err:
        print("### Toolchain doc — UNKNOWN")
        why = err.splitlines()[-1] if err else "no message"
        print(f"> The toolchain comparison failed (exit {p.returncode}): {why}")
        print("> Run it by hand: `python3 tools/check_toolchain_doc.py`")
        print()
    elif out:
        print("### Toolchain doc")
        for line in out.splitlines():
            print(f"> {line}" if not line.startswith(" ") else f">{line}")
        print(">")
        print("> Fix by reading each tool, not by editing from memory: "
              "`python3 tools/check_toolchain_doc.py`")
        print()
except Exception as exc:
    print("### Toolchain doc — UNKNOWN")
    print(f"> Could not run the toolchain comparison ({type(exc).__name__}: {exc}).")
    print()
PY

# ------------------------------------------------------------------ INTEGRATION
# A separate interpreter, same reasoning as the CI block above: a failure here
# must not be able to swallow the STATUS.md-derived sections that follow.
#
# WHY THIS EXISTS (added 2026-10-20, workflow audit)
#   Nothing used to compute branch/worktree/PR state at all -- STATUS.md's
#   "Waiting on you" carried a hand-maintained worktree-triage list that was
#   wrong in both directions at once (named branches long gone, omitted ones
#   that existed). tools/integration_report.py computes this instead of
#   recording it in prose. See that script's own docstring for the two-dot/
#   three-dot misreading this also guards against.
python3 - <<'PY'
import subprocess, sys

try:
    p = subprocess.run(
        [sys.executable, "tools/integration_report.py"],
        capture_output=True, text=True, timeout=30,
    )
    print("### Integration state — branches and worktrees vs `origin/main`")
    print("```")
    print((p.stdout or "(no output)").rstrip())
    print("```")
    if p.returncode != 0:
        print(f"> `tools/integration_report.py` exited {p.returncode}:")
        print(f"> {(p.stderr or '').strip()[:300]}")
    print()
except Exception as exc:
    print("### Integration state — UNKNOWN")
    print(f"> Could not run `tools/integration_report.py` ({type(exc).__name__}: {exc}).")
    print("> Run it by hand: `python tools/integration_report.py`")
    print()
PY

# -------------------------------------------------------------- DECISION QUEUE
# Also a separate interpreter. Reuses tools/health_report.py's ADR scanner
# (added 2026-10-20, workflow audit) rather than re-parsing docs/decisions.md
# here -- the "one checker, not two that can diverge" rule this file already
# follows for the Assumed section above.
python3 - <<'PY'
import datetime, sys

try:
    sys.path.insert(0, "tools")
    import health_report as hr

    adrs = hr._scan_adrs()
    if adrs.get("status") != "ran":
        print("### Decision queue — UNKNOWN")
        print(f"> Could not scan docs/decisions.md: {adrs.get('reason', '?')}")
        print()
    else:
        today = datetime.date.today()

        def _age(date_text: str) -> str:
            m = __import__("re").match(r"(\d{4}-\d{2}-\d{2})", date_text or "")
            if not m:
                return "age unknown"
            d = datetime.date.fromisoformat(m.group(1))
            return f"{(today - d).days}d old"

        proposed = adrs["proposed"]
        nonconforming = adrs["nonconforming"]
        print(f"### Decision queue — {len(proposed)} ADR(s) awaiting a human decision")
        for a in sorted(proposed, key=lambda a: a["date_text"]):
            print(f"- **{a['id']}** ({_age(a['date_text'])}) — {a['title']}")
        if nonconforming:
            print()
            print(f"**{len(nonconforming)} ADR(s) use a status value outside "
                  "docs/decisions.md's own template** (Proposed/Accepted/Rejected/"
                  "Superseded) and may be hiding an undecided one -- read, don't "
                  "assume:")
            for a in nonconforming:
                print(f"  - {a['id']}: status reads {a['status_text']!r}")
        print()
except Exception as exc:
    print("### Decision queue — UNKNOWN")
    print(f"> Could not run the ADR scan ({type(exc).__name__}: {exc}).")
    print()
PY

python3 - <<'PY'
import datetime, pathlib, re, subprocess, sys

status = pathlib.Path("STATUS.md")
if not status.exists():
    print("**MISSING: STATUS.md does not exist.** The digest has no source.")
    sys.exit(1)

txt = status.read_text()
missing = []

# --- staleness: STATUS.md's own date vs the newest commit it could describe ---
m = re.search(r"^#\s*PluginForge\s*—\s*Status\s*\((\d{4}-\d{2}-\d{2})\)", txt, re.M)
if not m:
    missing.append("the dated `# PluginForge — Status (YYYY-MM-DD)` title")
else:
    stamped = datetime.date.fromisoformat(m.group(1))

    # MEASURED AGAINST origin/main, NOT local HEAD -- corrected 2026-11-02.
    #
    # This block used to run `git log -1` with no revision, i.e. against whatever
    # the local checkout happened to be on, and only printed when HEAD was NEWER
    # than the stamp. Two defects, both of which fired on 2026-11-02 and are the
    # reason that day's truth pass was needed at all:
    #
    #   1. A staler checkout produced a SMALLER warning. Local main was 54
    #      commits behind origin/main, so this printed "18 day(s)" for what was
    #      really a 23-day, 59-commit gap. The alarm understated exactly the
    #      thing it exists to catch, in proportion to how bad the problem was.
    #   2. When HEAD is OLDER than the stamp it printed NOTHING -- violating this
    #      script's own rule, stated in its header: silence is the one forbidden
    #      output.
    #
    # origin/main is the right reference because that is what the project
    # integrates into; a feature branch's own tip says nothing about whether
    # STATUS.md describes the project. Falls back to HEAD only when there is no
    # origin/main (a fresh clone with no remote), and says so when it does.
    def _git(*args: str) -> str:
        try:
            return subprocess.run(
                ["git", *args], capture_output=True, text=True, timeout=10,
            ).stdout.strip()
        except Exception:
            return ""

    ref, ref_label = "origin/main", "origin/main"
    newest_day = _git("log", "-1", "--format=%ad", "--date=short", ref)
    if not newest_day:
        ref, ref_label = "HEAD", "HEAD (no origin/main found)"
        newest_day = _git("log", "-1", "--format=%ad", "--date=short", ref)
    try:
        newest = datetime.date.fromisoformat(newest_day) if newest_day else None
    except ValueError:
        newest = None

    # git reads a bare `--since=2026-11-02` as that date AT THE CURRENT CLOCK TIME, so
    # the same day's earlier commits vanished and the digest said "nothing has landed".
    since = f"{stamped}T00:00:00"
    n_since = _git("rev-list", "--count", f"--since={since}", ref) if newest else ""
    today = datetime.date.today()

    print(f"### STATUS.md — stamped {stamped}")
    if newest is None:
        # Loud, not silent: an unreadable git is a failure to measure, which is
        # not the same as "nothing to report".
        print(
            "> **STALENESS UNKNOWN** — could not read a commit date from git, so "
            "this digest cannot say whether STATUS.md describes the current repo. "
            "Treat every claim below as unverified until you check by hand."
        )
    elif newest > stamped:
        landed = f"{n_since} commit(s)" if n_since else "Commits"
        print(
            f"> **{landed} have landed on {ref_label} since this file was rewritten** "
            f"({(newest - stamped).days} day(s); newest is {newest}, today is {today}). "
            f"COLLABORATION.md §5 says it is rewritten at the end of any session that "
            f"changed something. Treat every claim below as that stale."
        )
        subjects = _git(
            "log", "--no-merges", "--format=%h %s", f"--since={since}", ref,
        ).splitlines()
        if subjects:
            print(">")
            print("> What landed in the gap — ask whether the lists below still hold:")
            for line in subjects[:10]:
                print(f">   - {line}")
            if len(subjects) > 10:
                print(f">   - …and {len(subjects) - 10} more (`git log --since={since} {ref}`)")
    elif newest < stamped:
        # Previously silent. A checkout behind the status file is the case where
        # the digest is MOST misleading, because every "current" claim below was
        # written against commits this tree does not have.
        print(
            f"> **THIS CHECKOUT IS BEHIND THE STATUS FILE.** {ref_label}'s newest "
            f"commit is {newest}, but STATUS.md is stamped {stamped} — it was "
            f"written against work this tree does not contain. Fetch before "
            f"trusting anything below, and do not reconcile STATUS.md from here."
        )
    elif not n_since:
        print("> **STALENESS UNKNOWN** — git could not count the commits since the stamp.")
    elif n_since != "0":
        print(
            f"> **{n_since} commit(s) landed on {ref_label} on the same day this file "
            f"was stamped** ({stamped}). Same-day is not the same as current — check "
            f"whether the rewrite came before or after them."
        )
    else:
        print(f"> Current: {ref_label}'s newest commit is {newest}, and nothing has landed since.")
    # A shallow clone counts only the commits it holds, which can be 1 instead of 60.
    if _git("rev-parse", "--is-shallow-repository") == "true":
        print("> This is a shallow clone, so any count above is a minimum.")
    print()


def section(pattern: str, label: str) -> str | None:
    """Return the body under the first heading matching `pattern`, or None."""
    m = re.search(rf"^##+\s*{pattern}.*?$(.*?)(?=^##\s|\Z)", txt, re.S | re.M)
    if not m:
        missing.append(label)
        return None
    # Trailing `---` belongs to the *next* section's header rule, not this body.
    return re.sub(r"\n-{3,}\s*$", "", m.group(1).strip()).strip()


# --- Broken: the bold headline of each numbered item, not the full prose ---
broken = section(r"Broken", "the `## Broken` section")
if broken is not None:
    items = re.findall(r"^\*\*(\d+\..+?)\*\*\s*(\*\(.+?\)\*)?", broken, re.M | re.S)
    print(f"### Broken — {len(items)} open")
    if not items:
        print("_(section present but no `**N. ...**` items parsed — check STATUS.md's format)_")
    for head, tag in items:
        head = " ".join(head.split())
        tag = " ".join(tag.split()) if tag else ""
        print(f"- **{head}** {tag}".rstrip())
    print()

# --- Assumed: titles only. The one number this project steers by. ---
assumed = section(r"Assumed", "the `## Assumed, never checked` section")
if assumed is not None:
    claims = re.findall(r"^\s*[-*]\s+\*\*(.+?)\*\*", assumed, re.M | re.S)
    print(f"### Assumed, never checked — {len(claims)} claims  ← the one number")
    if not claims and assumed.strip():
        print("_(section present but no `- **...**` items parsed — check STATUS.md's "
              "format, or run `tools/check.sh assumed`)_")
    else:
        try:
            sys.path.insert(0, "tools")
            import health_report as hr
            drift = hr._check_assumed_drift()
            if drift.get("status") == "ran" and drift.get("drifted"):
                print(f"**⚠ FORMAT DRIFT.** The section also contains "
                      f"{drift['bold_claims_in_prose']} bolded claim(s) with no "
                      f"leading `- **` bullet — invisible to the count above. Run "
                      f"`tools/check.sh assumed` for detail.")
        except Exception:
            pass
    for c in claims:
        print(f"- {' '.join(c.split())}")
    print()

# --- Next three + Waiting on you: verbatim. Short, and entirely actionable. ---
for pat, label in ((r"Next three", "the `## Next three things` section"),
                   (r"Waiting on you", "the `## Waiting on you` section")):
    body = section(pat, label)
    if body is not None:
        title = re.search(rf"^(##+\s*{pat}.*?)$", txt, re.M).group(1).lstrip("# ").strip()
        print(f"### {title}")
        print(body)
        print()

if missing:
    print("---")
    print("**DIGEST INCOMPLETE — STATUS.md no longer has the shape this script reads.**")
    for label in missing:
        print(f"- MISSING: {label}")
    print()
    print("Read STATUS.md directly this session, then fix `tools/status_digest.sh` or the")
    print("file's headings. Do not proceed on the assumption that a short digest means")
    print("little is open.")
    sys.exit(1)
PY
