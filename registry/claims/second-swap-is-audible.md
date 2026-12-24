+++
claim = "Audible discontinuity on the 2nd-generation DSP swap in a host"
state = "broken"
rank = 10
bugs = ["PF-073"]
+++

Needs a captured repro. "Not a very smooth transition." No `setParamValue`
flood in the log. A brief recompile gap is expected; a click is not.
