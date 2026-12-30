#!/usr/bin/env bash
set -euo pipefail

# PluginForge / Incant Audio local installer.
#
# Installs the VST3 bundles, the Standalone launchers, and a self-contained
# Python generation runtime, then writes ~/.config/pluginforge/config.json so the
# plugin can find generate.py and its interpreter WITHOUT any PLUGINFORGE_*
# environment variable. That last part is the point: a DAW started from a desktop
# launcher inherits none of this shell's environment, which is PF-065 / PF-071 —
# generation failed as an installed VST3 because the old install only PRINTED an
# `export PLUGINFORGE_LLM_SCRIPT=...` line for a shell the DAW never sees.
#
# config.json is a non-secret preferences file (ADR-032 §4). Credentials stay in
# .env, which this script only ever seeds from the example — it never writes a key.

# 3.11 for tomllib. Checked before anything is copied: with an older one the install
# would look fine and every generation would fail.
candidates=(python3 python3.14 python3.13 python3.12 python3.11)
python=""
for candidate in "${candidates[@]}"; do
  if "$candidate" -c 'import tomllib' >/dev/null 2>&1; then
    python="$candidate"
    break
  fi
done
[[ -n "$python" ]] || {
  printf 'error: Python 3.11 or newer is required (it runs the generation backend). Found: %s\n' \
         "$(python3 --version 2>/dev/null || printf 'none')" >&2
  exit 1
}

package_root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
vst3_dir="${PLUGINFORGE_VST3_DIR:-$HOME/.vst3}"
data_dir="${XDG_DATA_HOME:-$HOME/.local/share}/pluginforge"
bin_dir="${PLUGINFORGE_BIN_DIR:-$HOME/.local/bin}"
config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/pluginforge"

mkdir -p "$vst3_dir" "$data_dir" "$bin_dir" "$config_dir"
cp -a "$package_root/plugins/PluginForge Host.vst3" "$vst3_dir/"
cp -a "$package_root/plugins/PluginForge Synth.vst3" "$vst3_dir/"
cp -a "$package_root/runtime/." "$data_dir/"
install -m 0755 "$package_root/standalone/PluginForge Host" "$bin_dir/pluginforge-host"
install -m 0755 "$package_root/standalone/PluginForge Synth" "$bin_dir/pluginforge-synth"
install -m 0755 "$package_root/standalone/pluginforge-compile" "$bin_dir/pluginforge-compile"
printf 'Installed VST3 bundles in %s\n' "$vst3_dir"
printf 'Installed standalone launchers in %s\n' "$bin_dir"

generate_script="$data_dir/llm/generate.py"

# ── Python runtime ───────────────────────────────────────────────────────────
# A dedicated venv so the plugin depends on a known interpreter with known deps,
# not on whatever python3 (if any) a launcher-started DAW inherits.
venv_dir="$data_dir/venv"
python_bin=""
# Without the first set generation can't start. The rest are for single providers.
can_generate() { "$1" -c 'import tomllib, httpx, dotenv' >/dev/null 2>&1; }
has_every_package() {
  can_generate "$1" && "$1" -c 'import anthropic; from google import genai' >/dev/null 2>&1
}
venv_has_pip() {
  local py="$venv_dir/bin/python3"
  { "$py" -c 'import tomllib' && { "$py" -c 'import pip' || "$py" -m ensurepip; }; } >/dev/null 2>&1
}
install_packages() {
  "$venv_dir/bin/python3" -m pip install --quiet -r "$data_dir/requirements.txt"
}

if ! venv_has_pip; then
  # Whatever is there keeps an old Python through an upgrade, or was left half built.
  # Move it aside instead of clearing it: it can be a link, or hold the user's files.
  old_venv=""
  old_can_generate=false
  if [[ -e "$venv_dir" || -L "$venv_dir" ]]; then
    can_generate "$venv_dir/bin/python3" && old_can_generate=true
    old_venv="$(mktemp -u "$venv_dir.old-XXXXXX")"
    mv -T "$venv_dir" "$old_venv"
  fi
  # Offline the new one stays empty, so one that can generate is only given up once the new
  # one has the packages.
  if "$python" -m venv "$venv_dir" && venv_has_pip \
     && { [[ "$old_can_generate" == false ]] || install_packages; }; then
    [[ -z "$old_venv" ]] || \
      printf 'Moved the old Python venv to %s. Nothing uses it now. Look for files of yours before you delete it.\n' "$old_venv"
  else
    rm -rf "$venv_dir"   # only what the line above made
    [[ -z "$old_venv" ]] || mv -T "$old_venv" "$venv_dir"
  fi
fi

if venv_has_pip; then
  python_bin="$venv_dir/bin/python3"
  if install_packages; then
    printf 'The generation dependencies are in the Python venv at %s\n' "$venv_dir"
  else
    printf 'WARNING: pip install failed (offline?). The venv interpreter is recorded;\n'
    printf '         finish it later:  %q -m pip install -r %q\n' \
           "$python_bin" "$data_dir/requirements.txt"
  fi
elif can_generate "$venv_dir/bin/python3"; then
  python_bin="$venv_dir/bin/python3"
  printf 'WARNING: the Python venv at %s has no pip, and a new one could not be filled (offline?).\n' "$venv_dir"
  printf '         It has the packages, so it is still used, but they were not updated. Run this again when online.\n'
else
  # Any of them can already have the packages, not only the first one that is new enough.
  system="$python"
  for good in has_every_package can_generate; do
    for candidate in "${candidates[@]}"; do
      if "$good" "$candidate"; then
        system="$candidate"
        break 2
      fi
    done
  done
  python_bin="$(command -v "$system")"
  printf 'WARNING: "%s -m venv" does not work; recording the system Python (%s).\n' "$python" "$python_bin"
  printf '         On Debian or Ubuntu, install python3-venv and run this again. Or install the deps yourself:\n'
  printf '         %q -m pip install -r %q\n' "$python_bin" "$data_dir/requirements.txt"
fi

# ── Credentials file ─────────────────────────────────────────────────────────
# generate.py loads <data_dir>/.env (Path(__file__).parent.parent / ".env").
# Seed it from the example; never overwrite a file that already has real keys.
env_file="$data_dir/.env"
if [[ -f "$env_file" ]]; then
  printf 'Kept your existing %s\n' "$env_file"
elif [[ -f "$data_dir/.env.example" ]]; then
  cp "$data_dir/.env.example" "$env_file"
  printf 'Wrote a starter %s\n' "$env_file"
fi

# ── config.json — the file the plugin reads ──────────────────────────────────
# Merge into any existing file: never clobber active_provider / active_model /
# soundfetch_interpreter_path that the in-plugin picker may already have written.
config_file="$config_dir/config.json"
CFG_FILE="$config_file" GEN_SCRIPT="$generate_script" PY_BIN="$python_bin" "$python" - <<'PY'
import json, os, pathlib

path = pathlib.Path(os.environ["CFG_FILE"])
cfg = {}
if path.exists():
    try:
        loaded = json.loads(path.read_text())
        if isinstance(loaded, dict):
            cfg = loaded
    except ValueError:
        pass

cfg.setdefault("schema", 1)
cfg["generate_script_path"] = os.environ["GEN_SCRIPT"]
if os.environ["PY_BIN"]:
    cfg["python_path"] = os.environ["PY_BIN"]

path.parent.mkdir(parents=True, exist_ok=True)
path.write_text(json.dumps(cfg, indent=2) + "\n")
print(f"Updated {path} (generate_script_path, python_path; other keys preserved)")
PY

# Last, so that it is the last thing on the screen. The plugin can't even load without it.
if ! command -v faust >/dev/null || ! { ldconfig -p 2>/dev/null || /sbin/ldconfig -p; } | grep 'libfaust\.so' >/dev/null; then
  printf '\nInstalled, but FAUST IS MISSING, and nothing works without it. Install it now:\n'
  if command -v pacman >/dev/null; then printf '  sudo pacman -S faust\n'
  elif command -v apt-get >/dev/null; then printf '  sudo apt-get install faust libfaust2t64\n'
  else printf '  the package named faust, from your distribution\n'; fi
  exit 0
fi

printf '\nDone.\n'
printf 'Generation now works from any DAW, including one started from a desktop\n'
printf 'launcher — no PLUGINFORGE_* environment variables required.\n'
printf 'The default provider is free-tier; if it needs an API key, add it to:\n  %s\n' "$env_file"
