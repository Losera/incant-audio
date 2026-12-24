+++
claim = "A generated patch can declare `min = 0` on a resonance control"
state = "broken"
rank = 8
bugs = ["PF-085"]
+++

No prompt rule, no generator check and no host floor stops it, and
`ParamMap::mapSlotToZone` (`host/Source/ParamMap.h:130`) delivers the declared minimum to
the Faust zone verbatim — `fi.resonlp`'s `a1 = 1/Q` is then an immediate NaN. Real and
immediate on the bare DSP; shielded in practice only because `si.smoo` slews between the
host value and the zone, which is why it has never been observed live. The fix is a range
decision, not a one-line patch (Tier 2).
