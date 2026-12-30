#!/usr/bin/env bash
#
# The one entry point. Cost-ordered levels, cheapest first.
#
# WHY THIS EXISTS
#   This project's recurring defect is not bad code — it is believing a control
#   runs when it does not. Hooks that had never fired, CI green but 17 commits
#   behind, 276 tests passing in under two seconds with nothing making them run.
#   Every check below already existed. None of them were connected to a moment.
#
#   So this file invents no new verification. It only wires up what is here, and
#   orders it by what it costs to run, so there is never a reason to skip a level.
#
# USAGE
#   tools/check.sh fast        minutes  before every commit
#   tools/check.sh full        ~4 min   before every push (warm build, 2026-11-26)
#   tools/check.sh audio       full + corpus, not timed; after touching llm/ ($0)
#   tools/check.sh generation  minutes  after touching a prompt, report-only ($0)
#   tools/check.sh loops       ~2 min   what a user does, with things going wrong (built binaries, $0)
#   tools/check.sh quota       minutes  only with explicit authorization    (quota)
#
#   fast/full/audio are cumulative: full runs fast, audio runs full.
#   generation and quota are standalone (see each level's own comment for why).
#
# THE ONE NUMBER
#   tools/check.sh assumed   prints the size of the "Assumed, never
#   checked" list. Every iteration of work must move at least one claim out of
#   it. That number cannot be improved by writing documentation, which is the
#   entire point of using it.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

if [[ -t 1 ]]; then R=$'\e[31m'; G=$'\e[32m'; Y=$'\e[33m'; B=$'\e[1m'; N=$'\e[0m'
else R=""; G=""; Y=""; B=""; N=""; fi

FAILED=()
step() { printf '\n%s── %s%s\n' "$B" "$1" "$N"; }
ok()   { printf '%s  PASS%s  %s\n' "$G" "$N" "$1"; }
bad()  { printf '%s  FAIL%s  %s\n' "$R" "$N" "$1"; FAILED+=("$1"); }
skip() { printf '%s  SKIP%s  %s (%s)\n' "$Y" "$N" "$1" "$2"; }

# run <label> <command...>
run() {
  local label="$1"; shift
  local out
  if out="$("$@" 2>&1)"; then ok "$label"
  else
    bad "$label"
    printf '%s\n' "$out" | tail -25 | sed 's/^/        /'
  fi
}

have() { command -v "$1" >/dev/null 2>&1; }

# --------------------------------------------------------------------- levels

level_fast() {
  step "fast — unit tests and control wiring"
  # test_control_wiring.py is the one that matters most here: it asserts the
  # hooks are still shaped correctly AND still exit 2 on their red cases. A
  # green suite with dead hooks is what this project already shipped once.
  run "pytest (unit, no network, no faust)" \
      python -m pytest tests/ -m "not integration" -q
  if have cargo; then
    run "project records are valid and docs/BUGS.md matches them" \
        cargo run --quiet --locked --manifest-path tools/forge/Cargo.toml -- check
  else
    skip "project records" "cargo not on PATH; CI still checks them"
  fi
}

level_full() {
  level_fast
  step "full — prompt grounding, build, sanitizers"

  # No faust binary needed -- this compares generated text against
  # llm/voice_contract.json, not against the installed compiler. Catches a
  # hand-edit to host/Source/VoiceContract.generated.h or the instrument
  # prompt's spliced block, or a canonical-source edit nobody regenerated
  # from -- the two-places-hand-synced defect this file exists to close.
  run "voice-contract label list is not stale" \
      python tools/gen_voice_contract.py --check

  # No faust binary needed either -- this is a text comparison between
  # llm/prompts/system_prompt_presentation.txt and its two sources
  # (llm/prompts/system_prompt.txt + llm/presentation_block.txt). Catches a
  # hand-edit to the generated variant, or a canonical-block edit nobody
  # regenerated from, the same class of drift the voice-contract check above
  # guards against.
  run "presentation prompt variant is not stale" \
      python tools/gen_presentation_prompt.py --check

  # $0, no faust, no display, no build, no lock -- pure document parsing
  # of registry/. Wired in here, not left as
  # a comment-only mention (see tools/health_report.py's own "LANES AND WHY
  # THEY ARE SEPARATE" docstring) -- it had run exactly once, by hand, before
  # this. See docs/HEALTH_SCHEMA.md for what this lane measures and why.
  run "product-health lane (defect burden, planned work, known drifts)" \
      python tools/health_report.py --lane product

  if have faust; then
    run "stdlib block resolves against installed faust" \
        python tools/gen_stdlib_block.py --check
    run "every ns.func in the system prompt exists" \
        python tools/gen_stdlib_block.py --verify-prompt
    run "few-shot examples compile" \
        python -m pytest tests/test_prompt_stdlib.py -q
    # The completeness half (fixture <-> prompt) needs no compiler and already ran
    # in `fast`; this line is the half that does, named so the ladder shows it.
    run "the prompt's prose claims hold against the compiler" \
        python -m pytest tests/test_prompt_claims.py::TestClaimsHoldAgainstTheCompiler -q

    # Presentation affordance checker -- REPORTING ONLY, cannot fail this
    # ladder. Measures generation QUALITY (grouped controls, knob styling,
    # units, log tapers, distinct labels) against bench/ladder_corpus.json;
    # Brief F's validatePatch() gate is what owns CORRECTNESS. --report never
    # writes bench/presentation_baseline.json and always exits 0.
    step "presentation affordances (reporting only, cannot fail)"
    python bench/presentation_checker.py --report
  else
    skip "prompt grounding" "faust not on PATH"
  fi

  if have faust2sndfile; then
    run "render oracle self-test (known-answer patches)" \
        python bench/render_oracle.py --self-test
  else
    skip "render oracle self-test" "faust2sndfile not on PATH"
  fi

  # Structural sibling of the line above, on the SAME two PF-079 fixtures (it
  # imports them from render_oracle._SELF_TEST rather than keeping a copy). It
  # needs only `faust`, NOT faust2sndfile, so it runs in strictly more
  # environments than the render oracle -- CI included, which deliberately has
  # no faust2sndfile. ~70 ms for the whole suite.
  if have faust; then
    run "signal-graph structural self-test (PF-079 red cases)" \
        python bench/sig_check.py --self-test
  else
    skip "signal-graph structural self-test" "faust not on PATH"
  fi

  if have cmake && [[ -d "${JUCE_PATH:-$HOME/JUCE}" ]]; then
    run "configure host" \
        cmake -S host -B host/build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
              -DJUCE_PATH="${JUCE_PATH:-$HOME/JUCE}"
    # PF-029. This list used to stop at ParamPoolTsanTest, so the two behavioural
    # harnesses were built and run by CI and by NOTHING ELSE. That gap is what let
    # four consecutive pushes read as green locally while CI died at exit 132 in
    # OfflineRenderTest: the ladder was making a true statement about a smaller set
    # of tests than the remote gate runs, and the two never met (PF-026).
    #
    # UiDesignGallery is no longer build-only (changed 2026-08-11). It is built
    # here and RUN below, via tools/ui_iterate.sh --no-build.
    #
    # The old exemption reasoned "it makes no assertions, so there is nothing for
    # the ladder to run." That covered layout DRIFT correctly and quietly missed
    # HARNESS failure: the binary already returned 1 when a fixture stopped
    # compiling or a grid never settled, and nothing was reading that exit code.
    # Building it still matters for the original reason -- it reaches into editor
    # internals (PluginEditor.h:42-48, ParamGridPanel.h:91) and a rename there
    # would otherwise break it silently with every gate green, PF-029 mirrored.
    #
    # Still true, and still worth reading: TestLadderRunsWhatCIRuns cannot vet
    # any of this. Its "also run it, do not just compile it" relation is a name
    # filter, endswith("Test") (tests/test_control_wiring.py:770), and this
    # target does not match. The run below is real but unenforced -- do not read
    # the green parity test as having approved it.
    run "build the host and every test harness" \
        cmake --build host/build --target PluginForgeHost PluginForgeHost_Standalone \
              PluginForgeHost_VST3 PluginForgeSynth PluginForgeSynth_Standalone \
              PluginForgeSynth_VST3 ParamPoolTsanTest AuditionThreadingTest \
              OfflineRenderTest OfflineSynthRenderTest \
              PromptPanelThreadingTest EditorSessionTest JitTargetTest pf_cpu_shim \
              OutputGuardTest ParamMapTest StatePersistenceTest UiDesignGallery \
              ParamIdentityTest NoteRingTest NoteRingTsanTest ValidationGateTest \
              SoundfetchClientTest GenerationProfilesAutoTest UiIrTest \
              ThemeValidateTest PromptPanelPathResolutionTest ParamGridLayoutTest \
              GKnobGeometryTest AotEmitTest SwapModelTest

    # ── Three harnesses that existed and ran nowhere ─────────────────────────
    # Found 2026-07-30 while surveying the measurement surface: OutputGuardTest
    # (17 checks), ParamMapTest (46) and StatePersistenceTest (33) all had CMake
    # targets and appeared in neither this ladder nor the workflow. 96 assertions
    # that compiled and never executed.
    #
    # This is PF-029 inverted. There, CI ran harnesses the ladder did not; here,
    # NOTHING ran them, and both are the same defect -- a control believed to run
    # that does not. All three are pure/fast (no display, no network, seconds at
    # most), so there was never a cost reason for the omission.
    #
    # Adding them here also propagates to CI: TestLadderRunsWhatCIRuns parses the
    # workflow's harness list, so the workflow must gain them too or the relation
    # breaks -- which is the guard doing its job in the right direction.
    # ParamIdentityTest joined this list on 2026-08-02, in the same commit that
    # created it -- deliberately, and not as a follow-up. The rule it pins is a
    # one-way door (changing the derivation orphans saved projects), and this
    # repo's recurring defect is a control that exists and never runs: the three
    # harnesses named above, PF-047's scenario that was defined and never called,
    # and the five hooks that were mis-nested for a week. A test wired in later is
    # a test that was unwired for however long "later" turned out to be.
    # NoteRingTest joined on 2026-08-03 on the same principle, in the commit that
    # created it. Note it is here TWICE in effect: this ASan/UBSan run covers the
    # index arithmetic, and NoteRingTsanTest below covers the memory-ordering
    # claim the header actually makes. Running only one of the two would leave
    # half the header unchecked while printing a green line.
    # ValidationGateTest joined 2026-08-04 in the commit that created it, same
    # principle again: the post-compile validation gate (FaustEngine.cpp's
    # validatePatch()) is deterministic and needs no display, exactly like
    # StatePersistenceTest beside it.
    # SoundfetchClientTest joined 2026-08-13, in the commit that created it,
    # fixing three fatal, live-confirmed defects on a subprocess path that had
    # ZERO tests until this one -- the same "control that never ran" shape as
    # the three above, just discovered by a user report instead of a survey.
    # Pure juce_core, no display, no network (SOUNDFETCH_BIN points at a local
    # disposable script; nothing here spawns the real soundfetch CLI).
    # GenerationProfilesAutoTest joined the same day: EditorSessionTest never
    # builds with -DPF_IS_SYNTH=1, so it cannot reach
    # GenerationProfiles::resolveAuto()'s instrument-side branch -- exactly
    # the one the generator/synth-override fix touches. Pure juce_core, same
    # shape as SoundfetchClientTest.
    # PromptPanelPathResolutionTest joined 2026-08-20, in the commit that fixed
    # PF-065 (generate.py unresolvable from an installed VST3 -- confirmed in
    # REAPER). Same source/link set as StatePersistenceTest beside it, but no
    # message loop, no display, no JIT -- exercises resolveGenerateScript()
    # (PromptPanel.cpp) directly against scratch directories.
    # UiIrTest joined 2026-09-01, in the commit that created it (generated-plugin
    # faces, Step 1). UiIr schema 3 makes UiIr::parse()/toVar() a real
    # production path -- the state blob persists the IR as JSON -- and neither
    # had a direct test before. Pure juce_data_structures, no display.
    # ThemeValidateTest joined with ADR-035 Step 2, in the commit that created
    # it. ThemeValidate::validate() is the contrast gate a generated face passes
    # before a LookAndFeel is built from it -- a hand-authored or LLM-produced or
    # stale-cached Theme all reach it. Pure arithmetic on parsed RGB, links only
    # what UiIrTest does, no display.
    # ParamGridLayoutTest joined with ADR-035 gap 4 / session 018 track A4, in
    # the commit that created it -- ParamGridLayout.h's own header had named
    # this exact filename as never having existed since it was written; this is
    # that filename. ArchetypeLayout.h (host/Source/) is pure section/rect
    # arithmetic, same "no JUCE dependency" shape as ParamIdentityTest beside it.
    # GKnobGeometryTest joined with ADR-038 F1, in the commit that created it --
    # GKnobGeometry.h was factored out of GeneratedFaceLookAndFeel.h's
    # drawRotarySlider specifically so the bipolar-arc-start arithmetic could
    # run at this rung; GeneratedFaceLookAndFeel.h itself pulls in
    # juce_gui_basics and could never be this build's translation unit.
    # AotEmitTest joined with ADR-038 E1 (docs/sessions/020-generated-faces-v2.md
    # Track E), in the commit that created it. Same principle as every entry
    # above: a test that exists and never runs is this project's own recurring
    # defect. No display; it does shell out to a local `g++ -c` to round-trip
    # the emitted AOT header, but that is a build-time dependency already
    # required to build this repo at all, not a new one -- still deterministic
    # and fast (well under a second).
    # SwapModelTest runs the patch swap in every order instead of the one the machine
    # picks, and breaks the protocol on purpose to show each break is caught. About
    # a minute on four cores.
    local pure
    for pure in OutputGuardTest ParamMapTest StatePersistenceTest ParamIdentityTest \
                NoteRingTest ValidationGateTest SoundfetchClientTest \
                GenerationProfilesAutoTest UiIrTest ThemeValidateTest \
                PromptPanelPathResolutionTest ParamGridLayoutTest GKnobGeometryTest \
                AotEmitTest SwapModelTest; do
      local bin
      bin="$(find host/build -type f -name "$pure" 2>/dev/null | head -n1)"
      if [[ -n "$bin" ]]; then
        run "$pure" env timeout 300 "$bin"
      else
        skip "$pure" "binary not built"
      fi
    done

    # ── PF-036: the JIT's target CPU ─────────────────────────────────────────
    # CI preloads host/tools/pf_cpu_shim.cpp over llvm::sys::getHostCPUName() so
    # libfaust does not emit AVX-512 on runners that name the ISA but cannot
    # execute it. The ladder does NOT preload it for the harnesses below: this
    # box's CPU detection is honest, and running them host-native is the more
    # faithful rehearsal of what a user gets. What the ladder does run is the
    # test that the shim still works, because a silently-dead shim would put CI
    # back on a 1-in-5 coin flip with nothing saying so.
    local jittarget shim
    jittarget="$(find host/build -type f -name JitTargetTest 2>/dev/null | head -n1)"
    shim="$(find host/build -type f -name 'libpf_cpu_shim.so' 2>/dev/null | head -n1)"
    if [[ -n "$jittarget" && -n "$shim" ]]; then
      run "JitTargetTest (PF-036: the CPU shim still has teeth)" \
          env LD_PRELOAD="$shim" timeout 300 "$jittarget"
    else
      skip "JitTargetTest" "binary or pf_cpu_shim not built"
    fi

    local tsan
    tsan="$(find host/build/ParamPoolTsanTest_artefacts -type f -name ParamPoolTsanTest 2>/dev/null | head -n1)"
    if [[ -n "$tsan" ]]; then
      # halt_on_error makes any data race a non-zero exit. Expected stderr noise
      # (JUCE Timer assertions, LeakedObjectDetector) is not failure — the exit
      # code is. See host/tests/ParamPoolConcurrencyTest.cpp's header.
      run "ParamPool under ThreadSanitizer" \
          env TSAN_OPTIONS=halt_on_error=1 timeout 300 "$tsan"
    else
      skip "ThreadSanitizer" "ParamPoolTsanTest binary not built"
    fi

    # The audition-buffer swap (loadAuditionSample on the message thread vs
    # processBlock reading the same buffer on the audio thread). The fix is a
    # seq_cst Dekker handshake draining FaustEngine::audioBusy before the move;
    # this is the rung that makes that ordering argument an assertion rather
    # than a claim. Same 300 s ceiling as ParamPoolTsanTest above; the test
    # itself bounds its wall-clock hammering, so the timeout is a backstop, not
    # a race against the test's own clock. See host/tests/AuditionThreadingTest.cpp.
    local auditiontsan
    auditiontsan="$(find host/build/AuditionThreadingTest_artefacts -type f -name AuditionThreadingTest 2>/dev/null | head -n1)"
    if [[ -n "$auditiontsan" ]]; then
      run "audition-buffer swap under ThreadSanitizer" \
          env TSAN_OPTIONS=halt_on_error=1 timeout 300 "$auditiontsan"
    else
      skip "audition-buffer swap under ThreadSanitizer" "AuditionThreadingTest binary not built"
    fi

    # NoteRing's release/acquire pairing, under a real producer thread and a real
    # consumer thread. This is the rung that makes NoteRing.h's ordering comment
    # an assertion rather than a claim -- the note path from the on-screen
    # keyboard to processBlock crosses exactly this queue.
    local noteringtsan
    noteringtsan="$(find host/build -type f -name NoteRingTsanTest 2>/dev/null | head -n1)"
    if [[ -n "$noteringtsan" ]]; then
      run "NoteRing under ThreadSanitizer" \
          env TSAN_OPTIONS=halt_on_error=1 timeout 300 "$noteringtsan"
    else
      skip "NoteRing under ThreadSanitizer" "NoteRingTsanTest binary not built"
    fi

    # ── The two harnesses CI runs and this ladder did not (PF-029) ────────────
    # Both are ASan/UBSan. Both run under `timeout` because a hang here costs the
    # session's patience the way it costs CI its wall-clock budget.
    local render
    render="$(find host/build/OfflineRenderTest_artefacts -type f -name OfflineRenderTest 2>/dev/null | head -n1)"
    if [[ -n "$render" ]]; then
      # The objective half of the P6 battery: a hand-written corpus through the
      # real JIT + swap protocol + ParamPool + OutputGuard. Needs no display.
      # Same sanitizer options CI uses, so a divergence between the two is about
      # the machine and not about how they were invoked.
      run "OfflineRenderTest (objective P6 battery)" \
          env UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 ASAN_OPTIONS=abort_on_error=1 \
              timeout 300 "$render"
    else
      skip "OfflineRenderTest" "binary not built"
    fi

    # The same harness compiled as the INSTRUMENT target (PF_IS_SYNTH=1). Its
    # extra value is the build-time trait block -- acceptsMidi(), the release
    # tail, the bus layout -- which no other harness can reach, because console
    # apps get no JucePlugin_* defines and so all compile as effects.
    # No sanitizers on this one by design; see host/CMakeLists.txt.
    local synthrender
    synthrender="$(find host/build/OfflineSynthRenderTest_artefacts -type f -name OfflineSynthRenderTest 2>/dev/null | head -n1)"
    if [[ -n "$synthrender" ]]; then
      run "OfflineSynthRenderTest (same battery, instrument build)" \
          timeout 300 "$synthrender"
    else
      skip "OfflineSynthRenderTest" "binary not built"
    fi

    # The same harness under RealtimeSanitizer: an allocation, mutex, sleep or log line
    # anywhere below processBlock stops it, in code check_rt_safety.py can't see. Its
    # own build folder, because it needs Clang 20+ (host/CMakeLists.txt says why).
    # addr2line: Ubuntu's clang-20 package comes without a symboliser of its own.
    local clangxx="" candidate
    for candidate in clang++-20 clang++; do
      if have "$candidate" && [[ "$("$candidate" -dumpversion | cut -d. -f1)" -ge 20 ]]; then
        clangxx="$candidate"; break
      fi
    done
    if [[ -n "$clangxx" ]]; then
      local rtsan=host/build/rtsan rtsanbin
      run "configure the real-time safety build" \
          cmake -S host -B "$rtsan" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
                -DCMAKE_C_COMPILER="${clangxx/++/}" -DCMAKE_CXX_COMPILER="$clangxx" \
                -DJUCE_PATH="${JUCE_PATH:-$HOME/JUCE}"
      run "build OfflineRenderRtsanTest" cmake --build "$rtsan" --target OfflineRenderRtsanTest
      rtsanbin="$(find "$rtsan" -type f -name OfflineRenderRtsanTest 2>/dev/null | head -n1)"
      run "OfflineRenderRtsanTest (real-time safety of the audio thread)" \
          env RTSAN_OPTIONS="external_symbolizer_path=$(command -v addr2line)" \
              timeout 300 "${rtsanbin:-OfflineRenderRtsanTest-was-not-built}"
    else
      skip "OfflineRenderRtsanTest" "needs clang 20 or later"
    fi

    # The pitch gate's integration half: note 45 -> 110 Hz through the SAME
    # --capture binary as above, and the fixed-pitch fixture proving the gate
    # can fail. Marked `integration` and excluded from `fast`'s
    # `-m "not integration"` for exactly this reason -- level_fast runs BEFORE
    # this build, so a clean tree would otherwise skip it silently and never run
    # it, which is the dead-control failure this file's header names. This rung
    # is what gives it teeth.
    run "pitch gate (note 45 -> 110 Hz through the capture binary)" \
        python -m pytest tests/test_pitch_gate.py -q -m integration

    local promptpanel
    promptpanel="$(find host/build/PromptPanelThreadingTest_artefacts -type f -name PromptPanelThreadingTest 2>/dev/null | head -n1)"
    if [[ -z "$promptpanel" ]]; then
      skip "PromptPanelThreadingTest" "binary not built"
    elif [[ -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]]; then
      # Not squeamishness: this binary constructs juce::Components and pumps the
      # message loop, and with no display it HANGS rather than failing. CI wraps it
      # in xvfb-run for exactly this reason (.github/workflows/test.yml). A skip
      # that names the cause beats a 300s timeout that reads like a fault.
      skip "PromptPanelThreadingTest" "no DISPLAY/WAYLAND_DISPLAY — needs a display or xvfb-run"
    else
      run "PromptPanelThreadingTest (PF-006 regression)" \
          timeout 300 "$promptpanel"
    fi

    local session
    session="$(find host/build/EditorSessionTest_artefacts -type f -name EditorSessionTest 2>/dev/null | head -n1)"
    if [[ -z "$session" ]]; then
      skip "EditorSessionTest" "binary not built"
    elif [[ -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]]; then
      skip "EditorSessionTest" "no DISPLAY/WAYLAND_DISPLAY — needs a display or xvfb-run"
    else
      # Ten scenarios against the real editor, plus PNG snapshots into
      # artifacts/images/. The snapshots are the cheap part of an eye check:
      # look at them when the grid or the layout changed.
      run "EditorSessionTest (simulated human session)" \
          timeout 300 "$session"
    fi

    # ── The UI design instrument ─────────────────────────────────────────────
    # Two DIFFERENT failure semantics, and conflating them is what kept this
    # build-only for so long:
    #
    #   the GALLERY   exits non-zero only when the harness itself could not do
    #                 its job -- a fixture that stopped compiling, a grid that
    #                 never settled. That is a real regression class the build
    #                 alone cannot catch, so it is a HARD ladder failure.
    #   the LAYOUT    prints a semantic diff and always exits 0. Layout drift is
    #   DIFF          the POINT while iterating; a loop that goes red every time
    #                 a control moves is a loop that gets commented out. Report
    #                 only, exactly like the presentation-affordances step above.
    #
    # ui_iterate.sh --no-build is used rather than invoking the binary directly
    # so there is one implementation of the xvfb wrapper and the diff, not two.
    local gallery
    gallery="$(find host/build/UiDesignGallery_artefacts -type f -name UiDesignGallery 2>/dev/null | head -n1)"
    if [[ -z "$gallery" ]]; then
      skip "UiDesignGallery" "binary not built"
    elif [[ -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]] && ! command -v xvfb-run >/dev/null 2>&1; then
      skip "UiDesignGallery" "no DISPLAY/WAYLAND_DISPLAY and no xvfb-run"
    else
      run "UiDesignGallery renders every fixture" \
          timeout 900 tools/ui_iterate.sh --no-build
    fi
  else
    skip "host build" "cmake or JUCE_PATH missing"
  fi
}

level_audio() {
  level_full
  step "audio — does the generated DSP actually produce usable sound? (\$0, no quota)"
  if ! have faust2sndfile; then
    skip "render oracle over corpus (incl. tail check)" "faust2sndfile not on PATH"
    return
  fi
  # Renders every compiling patch in the benchmark corpus offline and asserts no
  # NaN/Inf, no silence, no DC runaway, no runaway gain, and no never-decaying
  # feedback. Also reports, per category, patches whose output stops the instant
  # the input does where the prompt implies a tail -- see TAIL_EXPECT_MS. This is
  # the automatable half of the P6 battery. The subjective half still needs ears.
  #
  # The driver lives in render_oracle.py, not here: this used to be a 24-line
  # heredoc that recomputed gate logic tools/health_report.py also recomputed, and
  # the two were free to drift apart with nothing to notice.
  #
  # PF-046: this gates on a FROZEN corpus, not on bench/results/results.json.
  # It used to read results.json -- the same file `level_quota` overwrites on
  # every benchmark run -- so the rung's verdict was a property of the last
  # nondeterministic model draw rather than of the change under test. Measured
  # 2026-07-31, same command and same code, two corpora: HEAD's results.json
  # failed 3 (runaway gain, two silent), the working tree's failed 1, with
  # DISJOINT failure sets. At an ~80% first-try compile rate a broken-but-
  # compiling patch is near-certain in every draw, so the rung was red
  # essentially always for reasons unrelated to the diff -- which is how a rung
  # stops being run.
  #
  # What this rung can control is the render path and the oracle; generation
  # quality belongs to `quota`, which still writes results.json and still
  # surfaces it. bench/ladder_corpus.json is real model output, frozen: 19
  # records taken from the 2026-07-31 ollama run, every one hand-checked to
  # render clean at the time it was committed. It changes only deliberately.
  # The oracle's own gates keep their teeth via the deterministic red cases in
  # `--self-test` (dead_delay, never_decays), which `full` already runs.
  run "render oracle over frozen ladder corpus" \
      python bench/render_oracle.py --corpus bench/ladder_corpus.json
}

level_quota() {
  # Deliberately NOT cumulative and deliberately hard to run by accident. Free-tier
  # quota is this project's binding constraint: gemini allows ~20 requests/DAY.
  if [[ "${1:-}" != "--i-authorize-spend" ]]; then
    printf '%s\n' \
      "" \
      "  ${B}quota${N} spends free-tier provider requests and will not run without consent." \
      "" \
      "    tools/check.sh quota --i-authorize-spend" \
      "" \
      "  Runs: python bench/run_benchmark.py --provider groq" \
      "  25 prompts, first-try compile rate, \$0 on the groq free tier." \
      "  Writes bench/results/results.json. Does NOT touch .prompt_baseline.json —" \
      "  overwriting the baseline is a separate, deliberate act." \
      ""
    return 2
  fi
  step "quota — benchmark re-run (spends free-tier requests)"
  run "25-prompt benchmark on groq" python bench/run_benchmark.py --provider groq
}

level_generation() {
  # A $0, local-model generation regression lane (tools/generation_lane.py,
  # added 2026-10-20, workflow audit). Deliberately NOT cumulative with
  # fast/full/audio -- it runs ~36 real local generations (12 effects x 3
  # reps) and takes minutes, not seconds, so folding it into `full` would slow
  # down every push for a check that is report-only by design (see that
  # script's own module docstring for why a noisy local-model measurement
  # must never be a pass/fail gate). REPORT-ONLY: always exits 0 regardless
  # of what it finds, same as `bench/presentation_checker.py --report`.
  if ! have ollama; then
    printf '%s\n' \
      "" \
      "  ${Y}generation${N} needs ollama on PATH (this machine has it; a fresh" \
      "  checkout elsewhere may not) and the model tools/generation_lane.py" \
      "  targets pulled (\`ollama pull qwen2.5-coder:7b-16k\` — ADR-012/CLAUDE.md's" \
      "  local-provider default)." \
      ""
    return 0
  fi
  step "generation — local-model regression lane (\$0, report-only)"
  python tools/generation_lane.py --run --reps 3
}

level_assumed() {
  # The project's tracked metric: the claims in registry/claims/ whose state is `assumed`.
  # A record that can't be read fails, because it may be one of them.
  python - <<'PY'
import pathlib, sys
sys.path.insert(0, "tools")
import registry

root = pathlib.Path(".")
claims = registry.claims_in(registry.load_claims(root), "assumed")
print(f"Assumed, never checked: {len(claims)} claims")
for c in claims.values():
    print(f"  - {c['claim']}")
unreadable = registry.unreadable(root)
for what in unreadable:
    print(f"  UNREADABLE  {what}")
raise SystemExit(1 if unreadable else 0)
PY
}

# ----------------------------------------------------------------------- main

usage() {
  # The header comment block is the help text — print it until the first line
  # that is not a comment, so the two can never drift apart.
  awk 'NR<3 {next} /^#/ {sub(/^# ?/,""); print; next} {exit}' "${BASH_SOURCE[0]}"
}

case "${1:-}" in
  fast)       level_fast ;;
  full)       level_full ;;
  audio)      level_audio ;;
  loops)      exec python tools/check_loops.py ;;
  quota)      shift; level_quota "${1:-}"; exit $? ;;
  generation) level_generation; exit $? ;;
  assumed)    level_assumed; exit $? ;;
  -h|--help|help|"") usage; exit 0 ;;
  *) printf 'unknown level: %s\n\n' "$1"; usage; exit 64 ;;
esac

printf '\n'
if (( ${#FAILED[@]} )); then
  printf '%sFAILED%s (%d): %s\n' "$R" "$N" "${#FAILED[@]}" "${FAILED[*]}"
  exit 1
fi
printf '%sall green%s\n' "$G" "$N"
