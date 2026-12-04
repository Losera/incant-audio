#!/usr/bin/env python3
"""deck's config must agree with the repository it gates (ADR-046).

deck keeps its per-project config OUTSIDE the repo
(~/.config/deck/projects/<project>.toml, lib/deck_loop.py:6), which is convenient
-- adopting deck changes no project file -- and dangerous, because nothing in the
repo can drift-check against a file the repo does not contain. Two things there
are load-bearing for this project and silently breakable:

  1. `task.fields` is the list of field names `deck task ready` REQUIRES before it
     will mark an issue agent:ready (bin/deck:496-499). The issue template is what
     actually asks the human for them. Rename a field in one and not the other and
     deck enforces a contract the template never asked for -- the issue can never
     become ready, with a confusing error.

  2. `checks.fast` runs at every turn end and `checks.pr` before a PR. PluginForge
     splits them (33 s vs the 511 s full ladder), and the split is only safe while
     everything `fast` ignores is still covered by `pr`.

Tests against the real config skip when it is absent, as in CI and on
machines that have not adopted deck. Synthetic red cases always run. This is the same
reasoning tools/check_deck_lanes.py gives for being report-only: a check that goes
red because an out-of-repo file is missing would be red in CI forever, and a
permanently red check gets deleted (COLLABORATION.md section 9).

NOT COVERED: whether the configured commands pass, whether they are the right
checks, or whether deck is installed at all. This compares declarations.
"""
from __future__ import annotations

import re
import importlib.util
import os
import pathlib
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import check_deck_lanes as cdl  # noqa: E402

# deck's own field-line regex, lib/deck_loop.py:54. Copied rather than imported
# because deck lives outside this repo and may not be installed; if it drifts,
# test_field_regex_still_matches_decks_own catches it.
FIELD_LINE = re.compile(r"^\s*[-*]\s*([^:\n]+?):[ \t]*(.*?)\s*$")

DECK_LOOP = Path.home() / "agent_workflow" / "deck" / "lib" / "deck_loop.py"


def _config() -> dict:
    path = cdl.config_path()
    if not path.exists():
        pytest.skip(f"no deck config at {path} (expected in CI / unadopted machines)")
    return tomllib.loads(path.read_text())


def _template_fields(rel: str) -> list[str]:
    path = ROOT / rel
    assert path.exists(), f"deck config names a template that does not exist: {rel}"
    text = path.read_text()
    # deck strips GitHub front matter before parsing (lib/deck_loop.py:243-252).
    if text.startswith("---"):
        text = text.split("---", 2)[-1]
    fields = []
    for line in text.splitlines():
        m = FIELD_LINE.match(line)
        if m:
            fields.append(m.group(1).strip())
    return fields


class TestTaskContractAgreement:
    """The template asks for exactly what deck enforces."""

    def test_config_names_a_template_that_exists(self):
        cfg = _config()
        rel = (cfg.get("task") or {}).get("template")
        if not rel:
            pytest.skip("no task.template configured; deck's stock template applies")
        assert (ROOT / rel).exists(), f"task.template points at a missing file: {rel}"

    def test_template_asks_for_every_enforced_field(self):
        cfg = _config()
        task = cfg.get("task") or {}
        rel = task.get("template")
        enforced = task.get("fields")
        if not rel or not enforced:
            pytest.skip("project does not override deck's task contract")

        asked = _template_fields(rel)
        missing = [f for f in enforced if f not in asked]
        assert not missing, (
            "deck will require these fields, but the issue template never asks for "
            f"them: {missing}\n"
            f"  enforced (task.fields in {cdl.config_path()}): {enforced}\n"
            f"  asked    ({rel}): {asked}\n"
            "An issue made from this template can never become agent:ready."
        )

    def test_template_asks_for_nothing_deck_ignores(self):
        """The inverse drift: a field the template demands that deck never checks
        reads as enforced and is not. Contract fields only -- the template's prose
        explanation below the contract block is not a field."""
        cfg = _config()
        task = cfg.get("task") or {}
        rel = task.get("template")
        enforced = task.get("fields")
        if not rel or not enforced:
            pytest.skip("project does not override deck's task contract")

        text = (ROOT / rel).read_text()
        if text.startswith("---"):
            text = text.split("---", 2)[-1]
        # Only the contract block: from "## Contract" to the first blank line
        # after the field list.
        block, seen = [], False
        for line in text.splitlines():
            if line.strip().startswith("## Contract"):
                seen = True
                continue
            if seen:
                if FIELD_LINE.match(line):
                    block.append(FIELD_LINE.match(line).group(1).strip())
                elif block:
                    break
        extra = [f for f in block if f not in enforced]
        assert not extra, (
            f"the template's contract block asks for fields deck does not enforce: {extra}\n"
            "Either add them to task.fields or move them out of the contract block, "
            "so a filled-in field is never silently optional."
        )

    def test_change_kind_default_is_a_legal_value(self):
        """`Change kind` is the one field deck validates by VALUE
        (lib/deck_loop.py:277-278), so the template's default must be legal or
        every fresh issue starts refused."""
        cfg = _config()
        task = cfg.get("task") or {}
        rel = task.get("template")
        if not rel:
            pytest.skip("no task.template configured")
        kinds = {"routine", "architecture", "contract", "schema",
                 "environment", "concurrency", "flow", "refactor"}
        text = (ROOT / rel).read_text()
        for line in text.splitlines():
            m = FIELD_LINE.match(line)
            if m and m.group(1).strip() == "Change kind":
                assert m.group(2).strip() in kinds, (
                    f"template's Change kind default {m.group(2)!r} is not one of {sorted(kinds)}"
                )
                return
        pytest.fail("template has no 'Change kind' field")

    @pytest.mark.skipif(not DECK_LOOP.exists(), reason="deck not installed here")
    def test_field_regex_still_matches_decks_own(self):
        """This file copies deck's FIELD_LINE regex. If deck's changes, the copy is
        wrong and every assertion above becomes unreliable."""
        text = DECK_LOOP.read_text()
        # deck quotes the pattern with ' -- accept either quote style so a
        # cosmetic requote upstream does not read as a drift.
        m = re.search(r"""FIELD_LINE = re\.compile\(r(['"])(.+?)\1\)""", text)
        assert m, "could not find FIELD_LINE in deck_loop.py; update this test"
        found = m.group(2)
        assert found == FIELD_LINE.pattern, (
            "deck's FIELD_LINE regex has changed:\n"
            f"  deck: {found}\n"
            f"  here: {FIELD_LINE.pattern}"
        )


class TestDeckLaneCoverage:
    """Everything checks.fast skips must still be covered by checks.pr."""

    def test_the_real_config_has_no_uncovered_paths(self):
        cfg = _config()
        checks = cfg.get("checks") or {}
        res = cdl.analyse(checks.get("fast", []), checks.get("pr", []))
        assert not res["uncovered"], (
            "paths ignored by checks.fast and never covered by checks.pr -- these run "
            f"in no deck lane while both report green: {res['uncovered']}"
        )
        assert not res["nonexistent"], (
            f"a lane names paths that are not on disk: {res['nonexistent']}"
        )

    # ---- red cases: the check must be seen failing -----------------------------
    #
    # CLAUDE.md: "A control counts only once it has been seen failing." These drive
    # tools/check_deck_lanes.py's analyse() directly with synthetic lanes, so they
    # hold whether or not deck is installed.

    def test_red_case_an_ignored_file_covered_by_nobody_is_reported(self):
        fast = ['pytest tests/ --ignore=tests/test_slow.py --ignore=tests/test_pitch_gate.py']
        pr = ['pytest tests/test_pitch_gate.py']          # test_slow.py named nowhere
        res = cdl.analyse(fast, pr)
        assert res["uncovered"] == ["tests/test_slow.py"]

    def test_red_case_an_empty_pr_lane_leaves_everything_uncovered(self):
        fast = ['pytest tests/ --ignore=tests/test_pitch_gate.py']
        res = cdl.analyse(fast, [])
        assert res["uncovered"] == ["tests/test_pitch_gate.py"]

    def test_red_case_a_lane_naming_a_deleted_file_is_reported(self):
        fast = ['pytest tests/ --ignore=tests/test_does_not_exist.py']
        pr = ['pytest tests/test_does_not_exist.py']
        res = cdl.analyse(fast, pr)
        assert "tests/test_does_not_exist.py" in res["nonexistent"]

    def test_red_case_a_fast_lane_target_that_does_not_exist_is_reported(self):
        """The P1 the codex verifier found on PR #123 (2026-11-28).

        analyse() collected explicit targets from `pr` only, so a POSITIONAL
        target named by `checks.fast` was existence-checked by nothing. The
        verifier's repro: `fast = ['pytest tests/test_does_not_exist.py']`
        with `pr = ['tools/check.sh full']` exited 0 claiming "every path
        either lane names exists", while running that same pytest target
        exited 4, "file or directory not found".

        Distinct from test_red_case_a_lane_naming_a_deleted_file_is_reported,
        where the path is reachable via the fast lane's --ignore= list; here
        it is reachable only as a fast-lane target.
        """
        fast = ['pytest tests/test_does_not_exist.py']
        pr = ['tools/check.sh full']
        res = cdl.analyse(fast, pr)
        assert "tests/test_does_not_exist.py" in res["nonexistent"]

    def test_a_fast_lane_target_is_not_pr_lane_coverage(self):
        """The fix must not weaken the coverage check it sits next to.

        Folding fast-lane targets into `covered` would let the fast lane
        vouch for a file the PR lane never runs -- the silent shrink this
        script exists to catch. Existence and coverage stay separate.
        """
        fast = ['pytest tests/ --ignore=tests/test_pitch_gate.py',
                'pytest tests/test_pitch_gate.py']
        res = cdl.analyse(fast, [])
        assert res["uncovered"] == ["tests/test_pitch_gate.py"]
        assert res["named_by_fast"] == ["tests/test_pitch_gate.py"]
        assert res["named_by_pr"] == []

    def test_green_case_the_ladder_covers_the_ignored_files(self):
        """The configuration this project actually uses: pr runs the ladder rather
        than naming files. Must NOT report the ignored files as uncovered."""
        fast = ['pytest tests/ --ignore=tests/test_pitch_gate.py']
        res = cdl.analyse(fast, ['tools/check.sh full'])
        assert res["uncovered"] == []
        assert res["covered_by_ladder"] is True
        assert res["pr_ladder_levels"] == ["full"]

    def test_green_case_explicit_naming_also_counts_as_coverage(self):
        fast = ['pytest tests/ --ignore=tests/test_pitch_gate.py']
        res = cdl.analyse(fast, ['pytest tests/test_pitch_gate.py'])
        assert res["uncovered"] == []
        assert res["covered_by_ladder"] is False

    def test_red_case_the_ladders_own_ignore_is_not_coverage(self):
        """The circularity an independent review demonstrated on 2026-11-27.

        `pr = ['tools/check.sh full']` was treated as covering the whole unit
        suite unconditionally. Patch the ladder's own pytest line to exclude a
        file that the deck lane ALSO excludes, and the file runs in no lane while
        both report green. analyse() must now name it."""
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            (root / "tools").mkdir()
            (root / "tests").mkdir()
            (root / "tests/test_pitch_gate.py").write_text("def test_s(): pass\n")
            text = (ROOT / "tools/check.sh").read_text().replace(
                'python -m pytest tests/ -m "not integration" -q',
                'python -m pytest tests/ -m "not integration" '
                '--ignore=tests/test_pitch_gate.py -q')
            (root / "tools/check.sh").write_text(text)
            res = cdl.analyse(['pytest tests/ --ignore=tests/test_pitch_gate.py'],
                              ['tools/check.sh full'], root)
            assert res["ignored_by_ladder"] == ["tests/test_pitch_gate.py"]
            assert res["uncovered"] == ["tests/test_pitch_gate.py"]

    def test_the_real_ladder_excludes_nothing_from_the_unit_lane(self):
        """Guard-the-guard: the test above only means something while the real
        ladder's unit lane carries no --ignore of its own. If that changes, the
        coverage claim needs rethinking, not a quietly-passing test."""
        assert cdl.ladder_ignored(ROOT) == set()

    def test_unreadable_ladder_is_not_read_as_nothing_ignored(self):
        """An absent check.sh must not silently mean 'excludes nothing'."""
        with tempfile.TemporaryDirectory() as td:
            with pytest.raises(FileNotFoundError):
                cdl.ladder_ignored(pathlib.Path(td))
            with pytest.raises(FileNotFoundError):
                cdl.analyse(['pytest tests/ --ignore=tests/test_slow.py'],
                            ['tools/check.sh full'], pathlib.Path(td))

    def test_an_ignore_value_is_never_mistaken_for_a_target(self):
        """`--ignore=tests/x.py` in the pr lane must not count as covering x.py."""
        res = cdl.analyse(['pytest tests/ --ignore=tests/test_x.py'],
                          ['pytest tests/ --ignore=tests/test_x.py'])
        assert res["uncovered"] == ["tests/test_x.py"]

    @pytest.mark.parametrize("command", [
        "echo tools/check.sh full", "false && tools/check.sh full",
        "tools/check.sh full --unknown", "printf 'tools/check.sh full'",
    ])
    def test_mentioning_the_ladder_is_not_running_it(self, command):
        res = cdl.analyse(['pytest tests/ --ignore=tests/test_pitch_gate.py'], [command])
        assert res["uncovered"] == ["tests/test_pitch_gate.py"]


class TestDeckConfigReports:
    @pytest.mark.parametrize("args,expected", [([], 0), (["--check"], 1)])
    def test_unreadable_ladder_reports_unknown_coverage(
        self, tmp_path, monkeypatch, capsys, args, expected
    ):
        config = tmp_path / "config.toml"
        config.write_text('[checks]\nfast = ["pytest tests/"]\npr = ["tools/check.sh full"]\n')
        monkeypatch.setenv(cdl.CONFIG_OVERRIDE, str(config))
        monkeypatch.setattr(cdl, "session_name", lambda: None)

        def unreadable(root):
            raise PermissionError("probe: unreadable ladder")

        monkeypatch.setattr(cdl, "ladder_ignored", unreadable)
        assert cdl.main(args) == expected
        output = capsys.readouterr().out
        assert "cannot determine coverage" in output
        assert "probe: unreadable ladder" in output
        assert "  ok " not in output

    @pytest.mark.parametrize("contents", [
        "not valid TOML", '[checks]\nfast = "pytest tests/"',
        '[checks]\nfast = [1]', 'checks = "not a table"',
    ])
    def test_malformed_config_is_reported_and_check_fails(self, tmp_path, monkeypatch, capsys, contents):
        config = tmp_path / "config.toml"
        config.write_text(contents)
        monkeypatch.setenv(cdl.CONFIG_OVERRIDE, str(config))
        monkeypatch.setattr(cdl, "session_name", lambda: None)
        assert cdl.main([]) == 0  # default is report-only
        assert "CANNOT READ" in capsys.readouterr().out
        assert cdl.main(["--check"]) == 1

    def test_absent_config_is_expected_on_unadopted_machines(self, tmp_path, monkeypatch, capsys):
        monkeypatch.setenv(cdl.CONFIG_OVERRIDE, str(tmp_path / "absent.toml"))
        monkeypatch.setattr(cdl, "session_name", lambda: None)
        assert cdl.main(["--check"]) == 0
        assert "not adopted" in capsys.readouterr().out

    def test_empty_fast_lane_is_not_a_gate(self, tmp_path, monkeypatch, capsys):
        config = tmp_path / "config.toml"
        config.write_text('[checks]\nfast = []\npr = ["tools/check.sh full"]\n')
        monkeypatch.setenv(cdl.CONFIG_OVERRIDE, str(config))
        monkeypatch.setattr(cdl, "session_name", lambda: None)
        assert cdl.main(["--check"]) == 1
        assert "gate is OFF" in capsys.readouterr().out

    def test_session_mismatch_fails_even_when_its_config_is_absent(self, tmp_path, monkeypatch, capsys):
        monkeypatch.setenv(cdl.CONFIG_OVERRIDE, str(tmp_path / "absent.toml"))
        monkeypatch.setattr(cdl, "session_name", lambda: "other-project")
        assert cdl.main(["--project", "PluginForge", "--check"]) == 1
        assert "MISMATCH" in capsys.readouterr().out

    def test_uncovered_file_makes_cli_fail(self, tmp_path, monkeypatch, capsys):
        config = tmp_path / "config.toml"
        config.write_text('[checks]\nfast = ["pytest tests/ --ignore=tests/test_pitch_gate.py"]\npr = []\n')
        monkeypatch.setenv(cdl.CONFIG_OVERRIDE, str(config))
        monkeypatch.setattr(cdl, "session_name", lambda: None)
        assert cdl.main(["--check"]) == 1
        assert "UNCOVERED" in capsys.readouterr().out


@pytest.fixture
def deck_parser(monkeypatch):
    if not DECK_LOOP.exists():
        pytest.skip("deck not installed; local contract parsing probe unavailable")
    monkeypatch.syspath_prepend(str(DECK_LOOP.parent))
    spec = importlib.util.spec_from_file_location("pilot_deck_loop", DECK_LOOP)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class TestLocalTaskReadiness:
    """Use deck's parser without creating an issue or granting agent:ready."""

    def test_template_is_refused_until_filled(self, deck_parser):
        cfg = _config()["task"]
        template = (ROOT / cfg["template"]).read_text().split("---", 2)[-1]
        assert deck_parser.missing_fields(template, cfg["fields"], template, cfg["unfilled"])
        values = ["Preserve policy", "tools/ tests/", "bash init.sh", "Two failed rounds",
                  "routine", "Losera", "1"]
        body = "\n".join(f"- {field}: {value}" for field, value in zip(cfg["fields"], values))
        assert deck_parser.missing_fields(body, cfg["fields"], template, cfg["unfilled"]) == []
        owner_prompt = next(line for line in template.splitlines() if line.startswith("- Owner:"))
        default_owner = body.replace("- Owner: Losera", owner_prompt)
        assert "Owner" in deck_parser.missing_fields(
            default_owner, cfg["fields"], template, cfg["unfilled"])
        for field, value in zip(cfg["fields"], values):
            empty = body.replace(f"- {field}: {value}", f"- {field}:")
            assert field in deck_parser.missing_fields(empty, cfg["fields"], template, cfg["unfilled"])
        wrong = body.replace("Change kind: routine", "Change kind: architectural")
        assert "Change kind (got: architectural)" in deck_parser.missing_fields(
            wrong, cfg["fields"], template, cfg["unfilled"])


def test_init_rejects_a_collection_count_below_its_floor():
    result = subprocess.run(["bash", str(ROOT / "init.sh")], cwd=ROOT,
                            env=dict(os.environ, PLUGINFORGE_COLLECT_FLOOR="1000000"),
                            capture_output=True, text=True, timeout=60)
    assert result.returncode == 1
    assert "suite has shrunk" in result.stdout
