# Incant Audio

> **Prompt to Real-Time DSP Audio Plugin in Seconds.**  
> *Powered by the PluginForge Synthesis Engine.*

[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://isocpp.org/)
[![JUCE 7](https://img.shields.io/badge/JUCE-7.0-orange.svg)](https://juce.com/)
[![Faust DSP](https://img.shields.io/badge/Faust-2.88.0-red.svg)](https://faust.grame.fr/)
[![LLVM JIT](https://img.shields.io/badge/LLVM-23.1.1-green.svg)](https://llvm.org/)
[![License: Proprietary](https://img.shields.io/badge/License-Proprietary-red.svg)](LICENSE)

**Incant Audio** turns natural language descriptions into real-time VST3 audio effects and monophonic synthesizers. Describe the sound or signal processor you want in plain English, and Incant Audio generates, validates, JIT-compiles, and loads native machine code into a live audio plugin—complete with dynamic GUI controls—without stopping playback.

---

## ⚡ Visual Showcase

<div align="center">
  <img src="docs/img/ui_generator_grouped.png" alt="Incant Audio grouped-control UI" width="850" />
  <p><em>A generated multi-parameter patch with grouped controls, parameter mapping, and physical audio units.</em></p>
</div>

<br/>

<div align="center">
  <img src="docs/img/ui_generate_then_play.png" alt="Incant Audio prompt panel and auditioning keyboard" width="850" />
  <p><em>Prompt input panel, provider/effect selectors, and the integrated QWERTY &amp; on-screen auditioning keyboard.</em></p>
</div>

---

## ✨ Key Capabilities

- 🎹 **Audio Effects & Monophonic Synths**: Describe lowpass filters, tube saturators, stereo choruses, ADSR monophonic synthesizers, or multi-stage effect chains.
- ⚡ **Lock-Free JIT Hot-Swap**: Faust DSL is compiled to native machine code via `libfaust` and `LLVM` on a background thread, then swapped under the running audio callback with no lock, no restart, and no reload of the host project. The swap drains in-flight audio blocks rather than blocking them, so the live patch is replaced within about one audio callback; LLVM teardown happens after the new DSP is already sounding. An audible discontinuity on a second-generation swap is a known open defect (PF-073, `docs/BUGS.md`).
- 🔄 **Self-Correcting LLM Feedback Loop**: If generated DSP fails compilation, compiler error output (`stderr`) is automatically fed back to the LLM for up to 3 repair retries.
- 🎛️ **Pre-allocated Dynamic Parameter Pool**: A fixed 64-slot dynamic parameter pool maps parameters to physical units (Hz, dB, ms, exponential/logarithmic curves) instantly exposed to host DAWs.
- 💬 **Live Iteration & Code Inspector**: View generated Faust source code directly inside the host UI. Check the **Refine** toggle to iterate on an existing DSP patch while preserving parameter settings.
- ⌨️ **Instant QWERTY & MIDI Auditioning**: Audition generated instruments immediately using your computer keyboard (QWERTY layout) or connected MIDI controllers.
- 🆓 **Provider-Agnostic LLM Layer**: Ships with free-by-default LLM integration out of the box (Gemini, Groq, OpenRouter, or local Ollama).

---

## 🏗️ Architecture & Synthesis Pipeline

```mermaid
graph LR
    User["User Prompt"] --> PromptPanel["JUCE Host UI"]
    PromptPanel --> Router["Microsecond Router\n(Effect vs Instrument)"]
    Router --> LLM["LLM Provider Adapter\n(Gemini / Groq / Ollama / OpenRouter / Claude)"]
    LLM --> Faust["Faust DSL Code"]
    Faust --> Validation{"Faust Compiler Validation"}
    Validation -- "Syntax Error (max 3 retries)" --> LLM
    Validation -- "Valid DSP Code" --> JIT["libfaust / LLVM JIT Engine"]
    JIT --> Swap["Zero-Lock Audio Thread Swap"]
    Swap --> AudioOut["Real-Time VST3 Audio"]
```

### Why Faust DSL over raw C++ or JSON IR?
Generating Faust algebraic DSL instead of raw C++ or a JSON intermediate representation buys a small, dense grammar that an LLM writes more reliably, built-in real-time safety in the generated signal processing, and instant target-agnostic compilation. An early comparison against Cmajor also favoured Faust (ADR-001, ADR-007), but its scores are void: they were measured on a prompt that has since been replaced, with an undetected truncation bug (ADR-009 verdict).

**On reliability, stated honestly.** Compile success is necessary and not sufficient: the compiler accepts patches that render silent, blow up in gain, or sit at DC. Of the patches the oracle can judge, groq compiles 91% and renders 80% safely; local ollama compiles 87% and renders 73% safely. That is a gap of **11 to 14 percentage points** (PF-079). Two root causes have been traced to specific Faust stdlib lines and fixed in the system prompt; the general gap is open, tracked, and the reason this project measures render-safety with an offline oracle rather than quoting a compile rate. See `docs/BUGS.md` and `STATUS.md` for the current numbers — and note that whether a generated plugin *sounds* like what was asked for has no instrument here and is not claimed.

---

## 🚀 Quickstart Guide

### 1. Prerequisites
- **CMake** 3.22+ & **Ninja**
- **C++17 Compiler** (GCC, Clang, or MSVC)
- **Python** 3.11+
- **JUCE 7.0.9** (pass its checkout with `-DJUCE_PATH=...`)
- **Faust & LLVM** libraries (`libfaust` 2.85+)

### 2. Environment Setup
Copy `.env.example` to `.env` and set your preferred free LLM provider API key:
```bash
cp .env.example .env
```
Supported free-tier providers: **Gemini**, **Groq**, **OpenRouter**, or local **Ollama** (`llama3`, `deepseek-r1`). Paid providers (Anthropic Claude) are supported and gated behind `PLUGINFORGE_ALLOW_PAID=1`.

### 3. Build the JUCE Host Plugin
```bash
cd host
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJUCE_PATH="$HOME/JUCE"
cmake --build build --target PluginForgeHost_Standalone PluginForgeHost_VST3 \
  PluginForgeSynth_Standalone PluginForgeSynth_VST3
```

### 4. Run & Audition
Launch either standalone application:
```bash
./build/PluginForgeHost_artefacts/Release/Standalone/PluginForge\ Host
./build/PluginForgeSynth_artefacts/Release/Standalone/PluginForge\ Synth
```

The VST3 bundles are written beneath each target's `Release/VST3` directory. To
create a versioned archive or install a packaged build locally, see
[`docs/distribution.md`](docs/distribution.md).

### Known generation limitations

- The registry's declared default Ollama model is `qwen2.5-coder:7b-16k`, not
  the stock `qwen2.5-coder:7b` pull — the stock model's 4096-token context
  leaves too little room for the system prompt and can truncate generated
  Faust silently. Create the larger-context model once, after pulling the
  base model:
  ```
  ollama pull qwen2.5-coder:7b
  printf 'FROM qwen2.5-coder:7b\nPARAMETER num_ctx 16384\n' | ollama create qwen2.5-coder:7b-16k -f -
  ```
  See PF-043 in [`docs/BUGS.md`](docs/BUGS.md).
- A known generated noise-gate fixture compiles but renders silence because its
  threshold is converted from dB twice. Compile success alone does not establish
  audible output; see PF-032 in [`docs/BUGS.md`](docs/BUGS.md).

---

## 🔬 Audio Developer & AI Architecture Deep Dive

### Real-Time Safe Audio Thread Handshake
The DSP engine uses a lock-free `enterAudio()` / `exitAudio()` drain guard bracketing `processBlock`. Faust DSP compilation occurs entirely on a background thread. ParamPool mappings and dynamic DSP pointers publish atomically *before* setting `ready = true`, preventing TOCTOU races and eliminating parameter-lookup errors during live audio playback.

### Dynamic Parameter Mapping Protocol
Parameters are pre-allocated once in `PluginProcessor::createParameterLayout()` and dynamic Faust controls are bound using an identity-keyed pool (`ParamIdentity` + `ParamMap`). Normalized host values (0.0 to 1.0) are seamlessly converted to real-world units (Hz, dB, ms).

### Automated Verification Ladder
All codebase changes pass a multi-tier automated test ladder:
- `tools/check.sh fast` (~2s) — Unit tests & control wiring guards.
- `tools/check.sh full` (~2min) — System prompt grounding, builds, and ThreadSanitizer (TSan) safety validation.
- `tools/check.sh audio` (~1min) — Offline render oracle test over the DSP corpus to verify signal safety (no NaN, DC offset, or runaway gain).

---

## 📁 Directory & Codebase Map

```
PluginForge/
├── host/                  # JUCE 7 Host Plugin (C++17)
│   ├── Source/            # FaustEngine, ParamPool, OutputGuard, UI Panels
│   └── tests/             # Unit, SPSC ring buffer, and integration test suites
├── llm/                   # Python Synthesis & Validation Pipeline
│   ├── generate.py        # LLM invocation & Faust validation loop
│   ├── providers.py       # Adapter for Gemini, Groq, Ollama, OpenRouter, Claude
│   ├── router.py          # Microsecond regex router (Effect vs Instrument)
│   └── prompts/           # System prompts with generated Faust stdlib docs
├── bench/                 # Render Oracle & Offline Perceptual Evaluation
├── dev-cockpit/           # Web dashboard for real-time telemetry & UI monitoring
├── examples/              # Idiomatic Faust DSP patches (.dsp)
├── artifacts/             # Screenshots, UI gallery fixtures, and audio samples
├── docs/                  # Architectural Decision Records (ADRs) & specs
└── tools/                 # Build gates, RT-safety checks, and check.sh ladder
```

---

## 🤝 Agentic Engineering & Open Governance

Incant Audio is developed via an explicit human-agent pairing protocol:
- **`CLAUDE.md`**: Project invariants, toolchain configuration, real-time safety rules, and test ladder specs.
- **`COLLABORATION.md`**: Protocol governing change reports, evidence verification standards, and architectural triggers.
- **`docs/decisions.md`**: the list of decisions (ADRs), one file each in `registry/adr/`.
- **`docs/BUGS.md`**: Every known bug (`PF-NNN`), generated from the records in `registry/bugs/`.

---

## 📄 License & Credits

- Core Engine: **Proprietary; all rights reserved** (see [LICENSE](LICENSE)).
- JUCE, Faust, LLVM, and other dependencies remain subject to their own terms.
  Public or commercial distribution requires a separate dependency-license review.
- Built with [JUCE Framework](https://juce.com/) and [Faust DSP Compiler](https://faust.grame.fr/).
