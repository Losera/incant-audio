"""The dev-cockpit server (dev-cockpit/server.py) starts, and answers /api/state.

Issue #132: the old default port was permanently taken on the dev machine, and with
no plugin running /api/state dropped the connection instead of answering 503.

Every server here binds a port the system picks and reads a temporary state file,
never the real /tmp/pluginforge_state.json. No plugin, no display.
"""
import importlib.util
import json
import re
import socket
import subprocess
import sys
import threading
import urllib.error
import urllib.request
from http.server import HTTPServer
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
SERVER = ROOT / "dev-cockpit" / "server.py"
SKILL = ROOT / ".claude" / "skills" / "cockpit" / "SKILL.md"
DEFAULT_PORT = 8766


@pytest.fixture
def cockpit():
    spec = importlib.util.spec_from_file_location("dev_cockpit_server", SERVER)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@pytest.fixture
def state_file(tmp_path):
    return tmp_path / "state.json"


@pytest.fixture
def get_state(cockpit, state_file, monkeypatch):
    """Returns a function that GETs /api/state and gives (status, body)."""
    monkeypatch.setattr(cockpit, "STATE_FILE", state_file)
    httpd = HTTPServer(("127.0.0.1", 0), cockpit.CockpitHandler)
    thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    thread.start()
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def get():
        url = f"http://127.0.0.1:{httpd.server_port}/api/state"
        try:
            with opener.open(url, timeout=10) as resp:
                return resp.status, resp.read().decode("utf-8")
        except urllib.error.HTTPError as exc:
            return exc.code, exc.read().decode("utf-8")

    yield get
    httpd.shutdown()
    httpd.server_close()
    thread.join(timeout=10)


def test_no_state_file_is_a_readable_503(get_state):
    status, body = get_state()
    assert status == 503
    assert "is the plugin running?" in body


@pytest.mark.parametrize("content", [b"{not json", b"", b'{"name": "\xff"}'],
                         ids=["malformed", "empty", "not-utf8"])
def test_unreadable_state_is_a_500(get_state, state_file, content):
    state_file.write_bytes(content)
    status, body = get_state()
    assert status == 500
    assert "Invalid state JSON" in body


def test_valid_state_is_returned(get_state, state_file):
    state = {"plugin": "Tremolo — slow", "params": [{"label": "Rate", "value": 0.5}]}
    state_file.write_text(json.dumps(state), encoding="utf-8")
    status, body = get_state()
    assert status == 200
    assert json.loads(body) == state


@pytest.mark.parametrize("argv, port", [([], DEFAULT_PORT), (["--port", "8799"], 8799)])
def test_which_port_it_listens_on(cockpit, monkeypatch, argv, port):
    asked = []

    class FakeServer:
        def __init__(self, address, handler):
            asked.append(address)

        def serve_forever(self):
            pass

    monkeypatch.setattr(cockpit, "HTTPServer", FakeServer)
    monkeypatch.setattr(sys, "argv", ["server.py", *argv])
    cockpit.main()
    assert asked == [("localhost", port)]


def test_a_taken_port_is_one_clear_line_and_a_nonzero_exit():
    with socket.socket() as taken:
        taken.bind(("127.0.0.1", 0))
        taken.listen()
        port = taken.getsockname()[1]
        result = subprocess.run(
            [sys.executable, str(SERVER), "--host", "127.0.0.1", "--port", str(port)],
            capture_output=True, text=True, timeout=30)
    assert result.returncode != 0
    output = (result.stdout + result.stderr).strip()
    assert len(output.splitlines()) == 1, output
    assert str(port) in output and "--port" in output


@pytest.mark.parametrize("path", [SERVER, SKILL], ids=["server.py", "SKILL.md"])
def test_the_docs_name_the_default_port(path):
    ports = set(re.findall(r"localhost:(\d+)", path.read_text(encoding="utf-8")))
    assert ports == {str(DEFAULT_PORT)}
