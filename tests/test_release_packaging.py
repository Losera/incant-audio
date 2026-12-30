import json
import os
import subprocess
import sys
import tarfile
from pathlib import Path

import pytest


ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "tools" / "package_release.sh"
INSTALL = ROOT / "tools" / "install_release.sh"


def _fake_package(tmp_path: Path) -> Path:
    """A minimal extracted release tree the installer can run against offline."""
    package = tmp_path / "package"
    (package / "plugins/PluginForge Host.vst3").mkdir(parents=True)
    (package / "plugins/PluginForge Synth.vst3").mkdir(parents=True)
    (package / "standalone").mkdir()
    (package / "runtime/llm").mkdir(parents=True)
    (package / "standalone/PluginForge Host").write_text("host")
    (package / "standalone/PluginForge Synth").write_text("synth")
    (package / "standalone/pluginforge-compile").write_text("compile")
    (package / "runtime/llm/generate.py").write_text("# runtime")
    # Empty so `pip install -r` is an instant no-op with the venv's bundled pip
    # (no network); a real release ships the four real deps here.
    (package / "runtime/requirements.txt").write_text("")
    (package / "runtime/.env.example").write_text("PLUGINFORGE_PROVIDER=ollama\n")
    (package / "install.sh").write_text(INSTALL.read_text())
    return package


def _install_env(tmp_path: Path) -> dict:
    env = os.environ.copy()
    env.pop("PLUGINFORGE_PYTHON", None)
    env.update(
        {
            "PLUGINFORGE_VST3_DIR": str(tmp_path / "vst3"),
            "PLUGINFORGE_BIN_DIR": str(tmp_path / "bin"),
            "XDG_DATA_HOME": str(tmp_path / "data"),
            "XDG_CONFIG_HOME": str(tmp_path / "config"),
        }
    )
    return env


def _fake_build(tmp_path: Path) -> Path:
    build = tmp_path / "build"
    artifacts = {
        "PluginForgeHost_artefacts/Release/VST3/PluginForge Host.vst3/Contents/x86_64-linux/plugin": "host",
        "PluginForgeSynth_artefacts/Release/VST3/PluginForge Synth.vst3/Contents/x86_64-linux/plugin": "synth",
        "pluginforge-compile": "compile",
        "PluginForgeHost_artefacts/Release/Standalone/PluginForge Host": "host-bin",
        "PluginForgeSynth_artefacts/Release/Standalone/PluginForge Synth": "synth-bin",
    }
    for relative, content in artifacts.items():
        path = build / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
    return build


def test_repository_does_not_grant_an_open_source_license():
    license_text = (ROOT / "LICENSE").read_text()
    readme = (ROOT / "README.md").read_text()
    assert "Copyright (c) 2026 Juan Naranjo" in license_text
    assert "All rights reserved" in license_text
    assert "No license or permission is granted" in license_text
    assert "License: GPL" not in readme
    assert "GPLv3 / MIT" not in readme


def test_package_contains_both_products_runtime_and_legal_files(tmp_path):
    build = _fake_build(tmp_path)
    output = tmp_path / "dist"
    result = subprocess.run(
        ["bash", str(PACKAGE), str(build), str(output)],
        cwd=ROOT,
        text=True,
        capture_output=True,
        check=True,
    )

    archive = Path(result.stdout.strip())
    assert archive.is_file()
    checksum = archive.with_suffix(archive.suffix + ".sha256")
    assert checksum.is_file()
    subprocess.run(
        ["sha256sum", "-c", checksum.name], cwd=output, check=True, capture_output=True
    )
    with tarfile.open(archive) as packaged:
        names = packaged.getnames()
    for plugin in ("Host", "Synth"):
        inside = f"plugins/PluginForge {plugin}.vst3/Contents/x86_64-linux"
        assert any(name.endswith(f"{inside}/plugin") for name in names)
        assert any(name.endswith(f"{inside}/pluginforge-compile") for name in names)
    assert any(name.endswith("standalone/pluginforge-compile") for name in names)
    assert any(name.endswith("standalone/PluginForge Host") for name in names)
    assert any(name.endswith("standalone/PluginForge Synth") for name in names)
    assert any(name.endswith("runtime/llm/generate.py") for name in names)
    assert any(name.endswith("runtime/llm/providers.toml") for name in names)
    assert any(name.endswith("LICENSE") for name in names)
    assert any(name.endswith("install.sh") for name in names)


def test_package_refuses_a_partial_release_build(tmp_path):
    result = subprocess.run(
        ["bash", str(PACKAGE), str(tmp_path / "missing"), str(tmp_path / "dist")],
        cwd=ROOT,
        text=True,
        capture_output=True,
    )
    assert result.returncode == 1
    assert "required release artifact not found" in result.stderr


def test_installer_uses_user_selected_destinations(tmp_path):
    package = _fake_package(tmp_path)
    env = _install_env(tmp_path)
    subprocess.run(
        ["bash", str(package / "install.sh")], env=env, text=True,
        capture_output=True, check=True,
    )

    assert (tmp_path / "vst3/PluginForge Host.vst3").is_dir()
    assert (tmp_path / "vst3/PluginForge Synth.vst3").is_dir()
    assert (tmp_path / "bin/pluginforge-host").is_file()
    assert (tmp_path / "bin/pluginforge-synth").is_file()
    assert (tmp_path / "bin/pluginforge-compile").is_file()   # the standalone looks beside itself
    assert (tmp_path / "data/pluginforge/llm/generate.py").is_file()


def _python_shims(tmp_path: Path, **versions: str) -> str:
    """A PATH where each named interpreter reports an old Python, or is the real one."""
    shims = tmp_path / "shims"
    shims.mkdir()
    for name in ("python3", "python3.14", "python3.13", "python3.12", "python3.11"):
        body = (f'exec "{sys.executable}" "$@"' if versions.get(name) == "real" else
                'if [ "$1" = --version ]; then echo "Python 3.10.12"; else exit 1; fi')
        (shims / name).write_text(f"#!/bin/sh\n{body}\n")
        (shims / name).chmod(0o755)
    return f"{shims}{os.pathsep}{os.environ['PATH']}"


def test_installer_refuses_an_old_python_before_copying_anything(tmp_path):
    package = _fake_package(tmp_path)
    env = {**_install_env(tmp_path), "PATH": _python_shims(tmp_path)}
    result = subprocess.run(["bash", str(package / "install.sh")], env=env, text=True,
                            capture_output=True)
    assert result.returncode == 1
    assert "3.11 or newer" in result.stderr and "3.10.12" in result.stderr
    assert not (tmp_path / "vst3").exists() and not (tmp_path / "data").exists()


@pytest.mark.parametrize("has_program, has_library", [(True, True), (False, True), (True, False)])
def test_installer_ends_with_a_missing_faust(tmp_path, has_program, has_library):
    """The plugin can't load without libfaust, and can't check a patch without faust."""
    tools = tmp_path / "tools"
    tools.mkdir()
    for folder in os.environ["PATH"].split(os.pathsep):
        for tool in Path(folder).glob("*") if Path(folder).is_dir() else ():
            if tool.name not in ("faust", "ldconfig") and not (tools / tool.name).is_symlink():
                (tools / tool.name).symlink_to(tool)
    _shim(tools / "ldconfig", f"echo {'libfaust.so.2' if has_library else 'libc.so.6'}")
    if has_program:
        _shim(tools / "faust", "exit 0")
    done = subprocess.run(["bash", str(_fake_package(tmp_path) / "install.sh")], check=True, text=True,
                          env={**_install_env(tmp_path), "PATH": str(tools)}, capture_output=True)
    assert ("FAUST IS MISSING" in done.stdout) == (not (has_program and has_library))
    assert ("Generation now works" in done.stdout) == (has_program and has_library)


def test_installer_uses_a_newer_python_when_the_default_is_old(tmp_path):
    package = _fake_package(tmp_path)
    env = {**_install_env(tmp_path), "PATH": _python_shims(tmp_path, **{"python3.12": "real"})}
    subprocess.run(["bash", str(package / "install.sh")], env=env, check=True, capture_output=True)
    subprocess.run([str(tmp_path / "data/pluginforge/venv/bin/python3"), "-c", "import tomllib"],
                   check=True)


def _old_venv(where: Path) -> None:
    (where / "bin").mkdir(parents=True)
    (where / "bin/python3").write_text("#!/bin/sh\nexit 1\n")
    (where / "bin/python3").chmod(0o755)
    (where / "thesis.txt").write_text("mine")


@pytest.mark.parametrize("linked", [False, True])
def test_an_upgrade_replaces_a_venv_with_an_old_python(tmp_path, linked):
    """The old one is moved, never emptied: it can be a link, or hold the user's files."""
    package = _fake_package(tmp_path)
    data = tmp_path / "data/pluginforge"
    venv = data / "venv"
    real = tmp_path / "elsewhere" if linked else venv
    _old_venv(real)
    if linked:
        data.mkdir(parents=True)
        venv.symlink_to(real)
    env = _install_env(tmp_path)
    subprocess.run(["bash", str(package / "install.sh")], env=env, check=True, capture_output=True)
    subprocess.run([str(venv / "bin/python3"), "-c", "import tomllib"], check=True)
    [moved] = data.glob("venv.old-*")
    assert (moved / "thesis.txt").read_text() == "mine"
    if linked:
        assert moved.is_symlink() and (real / "thesis.txt").read_text() == "mine"


def test_a_failed_rebuild_puts_the_old_venv_back(tmp_path):
    """Debian without python3-venv: `-m venv --help` works and creating one does not."""
    package = _fake_package(tmp_path)
    venv = tmp_path / "data/pluginforge/venv"
    _old_venv(venv)
    env = _install_env(tmp_path)
    shim = tmp_path / "shim"
    shim.mkdir()
    (shim / "python3").write_text(
        "#!/usr/bin/env bash\n"
        'if [ "$1" = "-m" ] && [ "$2" = "venv" ]; then mkdir -p "$3/half"; exit 1; fi\n'
        f'exec {sys.executable} "$@"\n')
    (shim / "python3").chmod(0o755)
    env["PATH"] = f"{shim}:{env['PATH']}"
    out = subprocess.run(["bash", str(package / "install.sh")], env=env, text=True,
                         check=True, capture_output=True).stdout
    assert (venv / "thesis.txt").read_text() == "mine"
    assert not (venv / "half").exists() and not list(venv.parent.glob("venv.old-*"))
    assert "does not work" in out
    config = json.loads((tmp_path / "config/pluginforge/config.json").read_text())
    assert config["python_path"] == str(shim / "python3")


def _shim(path: Path, body: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(f"#!/bin/sh\n{body}\n")
    path.chmod(0o755)


@pytest.mark.parametrize("old, online, kept, says", [
    # pip can be added
    ('*ensurepip*) exit 0;; *"pip install"*) exit 1;;', False, True, "pip install failed"),
    # it can't, and the packages are there: replaced only by a venv that has them too
    ("*pip*) exit 1;;", False, True, "were not updated"),
    ("*pip*) exit 1;;", True, False, "Moved the old Python venv"),
    # it lacks what a single provider needs, and still generates with the others
    ("*pip*|*genai*|*anthropic*) exit 1;;", False, True, "were not updated"),
    # it can't generate: nothing to keep
    ("*pip*|*httpx*) exit 1;;", False, False, "Moved the old Python venv"),
])
def test_a_venv_without_pip_is_only_given_up_for_a_better_one(tmp_path, old, online, kept, says):
    package = _fake_package(tmp_path)
    venv = tmp_path / "data/pluginforge/venv"
    _shim(venv / "bin/python3", f'case "$*" in {old} *import*pip*) exit 1;; esac')
    (venv / "old").touch()
    if not online:
        (package / "runtime/requirements.txt").write_text("not-a-real-package\n")
    env = {**_install_env(tmp_path), "PIP_NO_INDEX": "1"}
    out = subprocess.run(["bash", str(package / "install.sh")], env=env,
                         text=True, check=True, capture_output=True).stdout
    assert (venv / "old").exists() == kept and says in out, out
    assert len(list(venv.parent.glob("venv.old-*"))) == (not kept)
    config = json.loads((tmp_path / "config/pluginforge/config.json").read_text())
    assert config["python_path"] == str(venv / "bin/python3")


def test_a_dangling_venv_link_is_moved_and_replaced(tmp_path):
    package = _fake_package(tmp_path)
    venv = tmp_path / "data/pluginforge/venv"
    venv.parent.mkdir(parents=True)
    venv.symlink_to(tmp_path / "gone")
    subprocess.run(["bash", str(package / "install.sh")], env=_install_env(tmp_path), check=True,
                   capture_output=True)
    assert (venv / "bin/python3").exists() and not venv.is_symlink()
    [moved] = venv.parent.glob("venv.old-*")
    assert moved.is_symlink() and not (tmp_path / "gone").exists()


@pytest.mark.parametrize("missing, best", [
    ({"python3": "httpx", "python3.14": "httpx"}, "python3.13"),
    ({"python3": "httpx", "python3.14": "genai"}, "python3.13"),
    ({"python3": "httpx", "python3.14": "anthropic"}, "python3.13"),
    ({"python3": "httpx", "python3.14": "genai", "python3.13": "httpx"}, "python3.14"),
])
def test_without_a_venv_it_records_the_python_with_most_packages(tmp_path, missing, best):
    package = _fake_package(tmp_path)
    shims = tmp_path / "shims"
    # Every version the installer tries, or it would find this machine's own.
    missing = {"python3.12": "httpx", "python3.11": "httpx", **missing}
    for name in ("python3", "python3.14", "python3.13", "python3.12", "python3.11"):
        _shim(shims / name, f'case "$*" in "-m venv"*|*{missing.get(name, "nothing")}*) exit 1;; *import*) exit 0;; esac\n'
                            f'exec "{sys.executable}" "$@"')
    env = {**_install_env(tmp_path), "PATH": f"{shims}{os.pathsep}{os.environ['PATH']}"}
    subprocess.run(["bash", str(package / "install.sh")], env=env, check=True, capture_output=True)
    config = json.loads((tmp_path / "config/pluginforge/config.json").read_text())
    assert config["python_path"] == str(shims / best)


def test_an_upgrade_keeps_a_good_venv(tmp_path):
    package = _fake_package(tmp_path)
    env = _install_env(tmp_path)
    subprocess.run(["bash", str(package / "install.sh")], env=env, check=True, capture_output=True)
    kept = tmp_path / "data/pluginforge/venv/kept"
    kept.touch()
    subprocess.run(["bash", str(package / "install.sh")], env=env, check=True, capture_output=True)
    assert kept.exists()


def test_installer_writes_a_config_the_plugin_can_read(tmp_path):
    """PF-065: the installer's job is a config.json the plugin finds with no
    PLUGINFORGE_* env var — generate_script_path + a venv interpreter."""
    package = _fake_package(tmp_path)
    env = _install_env(tmp_path)
    subprocess.run(
        ["bash", str(package / "install.sh")], env=env, text=True,
        capture_output=True, check=True,
    )

    venv_python = tmp_path / "data/pluginforge/venv/bin/python3"
    assert venv_python.is_file(), "the installer creates a dedicated venv"

    config = json.loads((tmp_path / "config/pluginforge/config.json").read_text())
    assert config["generate_script_path"] == str(tmp_path / "data/pluginforge/llm/generate.py")
    assert config["python_path"] == str(venv_python)
    assert config["schema"] == 1

    # .env is seeded from the example, not left absent
    assert (tmp_path / "data/pluginforge/.env").read_text() == "PLUGINFORGE_PROVIDER=ollama\n"


def test_installer_preserves_picker_written_config_keys(tmp_path):
    """A user who set a provider in the in-plugin picker before (re-)installing
    must not lose it — the installer merges, it does not overwrite."""
    package = _fake_package(tmp_path)
    env = _install_env(tmp_path)

    config_path = tmp_path / "config/pluginforge/config.json"
    config_path.parent.mkdir(parents=True)
    config_path.write_text(json.dumps({
        "schema": 1,
        "active_provider": "groq",
        "active_model": "openai/gpt-oss-120b",
        "soundfetch_interpreter_path": "/home/u/soundfetch/.venv/bin/python3",
        "generate_script_path": "/stale/path/generate.py",
    }) + "\n")

    subprocess.run(
        ["bash", str(package / "install.sh")], env=env, text=True,
        capture_output=True, check=True,
    )

    config = json.loads(config_path.read_text())
    assert config["active_provider"] == "groq"
    assert config["active_model"] == "openai/gpt-oss-120b"
    assert config["soundfetch_interpreter_path"] == "/home/u/soundfetch/.venv/bin/python3"
    # the paths the installer owns are refreshed
    assert config["generate_script_path"] == str(tmp_path / "data/pluginforge/llm/generate.py")
    assert config["python_path"] == str(tmp_path / "data/pluginforge/venv/bin/python3")


def test_installer_records_system_python_when_venv_unavailable(tmp_path, monkeypatch):
    """If `python3 -m venv` can't run, the installer still records a usable
    interpreter (the system python3) rather than leaving python_path unset."""
    package = _fake_package(tmp_path)
    env = _install_env(tmp_path)

    # A shim `python3` whose `-m venv --help` fails, everything else passes through.
    shim_dir = tmp_path / "shim"
    shim_dir.mkdir()
    real_python = subprocess.run(
        ["bash", "-c", "command -v python3"], text=True, capture_output=True, check=True
    ).stdout.strip()
    (shim_dir / "python3").write_text(
        f'#!/usr/bin/env bash\n'
        f'if [ "$1" = "-m" ] && [ "$2" = "venv" ]; then exit 1; fi\n'
        f'exec {real_python} "$@"\n'
    )
    (shim_dir / "python3").chmod(0o755)
    env["PATH"] = f"{shim_dir}:{env['PATH']}"

    subprocess.run(
        ["bash", str(package / "install.sh")], env=env, text=True,
        capture_output=True, check=True,
    )

    config = json.loads((tmp_path / "config/pluginforge/config.json").read_text())
    assert config["python_path"] == str(shim_dir / "python3")
    assert not (tmp_path / "data/pluginforge/venv").exists()
