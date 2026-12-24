+++
claim = "`score_efficacy.py --judge` spends quota"
state = "broken"
rank = 9
+++

Not filed as a bug; medium. Takes a lock
(`bench/score_efficacy.py:558,569`); the quota cost is the real remaining half.
