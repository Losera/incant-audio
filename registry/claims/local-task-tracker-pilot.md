+++
claim = "The beads task tracker works for this repository on one machine"
state = "works"
check = "python3 tools/check_beads_pilot.py"
+++

**Local workflow pilot** `python3 tools/check_beads_pilot.py` proved safe stealth initialization, Dolt backup/restore (including version history), and explicit linked-worktree store access. `tests/test_deck_task_contract.py` exercises lane drift and task readiness without granting dispatch. No live hook callback or remote recovery is claimed.
