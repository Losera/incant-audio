# The picture engine

**Status: proposed.** A prototype exists outside the app, on a private page of the
owner's called "Incant picture engine". That page also holds the source of the engine, the six faces
and the checker. Nothing in the app has changed, and no accepted ADR changes until the owner approves
the wording. The direction behind this is in `docs/records/architecture-direction-2026-12-30.md`,
section 4.

## 1. What it is

Incant already turns words into a sound program (Faust) and runs it. The picture engine does the
same for the plugin's face:

1. The model reads the plugin's Faust source, its controls and the person's words.
2. It invents one idea and writes it as a small program, a **face**. There is no list of layouts,
   motifs or themes to choose from.
3. A checker runs the face without showing it, and refuses it with reasons if it is weak or unsafe.
4. The engine draws it live from the controls and the sound. No model runs while it draws.

This overturns the main idea of ADR-044 (proposed), where the model picks from parts we designed.

## 2. How a face works

A face is one JavaScript object:

| Part | What it does |
|---|---|
| `idea` | One sentence: what this is, and what the controls do to it |
| `colours`, `look` | What a person can change by hand, without a model |
| `setup`, `step` | Its memory, moved forward 60 times a second |
| `controls` | Where each control sits in the picture, for every value |
| `draw` | Shapes, curves, gradients, soft fields, text and groups |

**The engine owns what must never go wrong.** It draws each control's ring, name and value, and
works out dragging from the control's path. A face can't hide a control or make it unreadable.

**It is deterministic.** Time moves in fixed steps of 1/60 s. Randomness and noise are seeded. A face
is given no clock, network, page or `Math.random`. The same project, controls, seed and sound give
the same picture.

**Faces and painting are separate.** Each frame comes out as a plain list of numbers and strings.
A small painter turns the list into pixels. The browser and the plugin each need only their own
painter, and faces never touch a graphics library.

**Three ways to change a face:** drag its look sliders and colours, ask in words, or edit the code.
Earlier versions are kept.

## 3. What the checker refuses

- Faces that don't load, crash, never finish, draw nothing, or draw too much for smooth motion.
- Controls that are missing, off the stage, too close together, barely move, or drift with time or sound.
- Controls that hardly change the picture, and faces that ignore the sound.
- Faces whose most different settings look alike. This is the "broad" test.
- Large areas flashing more than three times a second, the WCAG 2.2 limit [5].

It can't judge whether a face is beautiful, original or right for the plugin. That is the owner's
call, like listening is for sound.

## 4. The test

Four plugins that Incant generated earlier, plus the compressor twice more with a request about its
look. Six separate Claude helpers each wrote one face. Each was given only the plugin, the request
and the guide, and not the owner's ratings, this conversation or the other faces. Three reported
seeing a fragment of another helper's code in a process list, and said they didn't use it.

| Plugin | Look asked for | What it invented |
|---|---|---|
| Echo | None | A lake serpent. The head is the guitar, and each hump is a copy |
| Wind tunnel | None | A cloth carp streamer that swallows drum hits and breathes |
| Ring-modulated bell | None | A chequered fritillary flower. The chequers are one wave times another |
| Compressor | None | Clay on a potter's wheel, pressed in by a sprung strip of wood |
| Compressor | "rain on a window at night" | Streams of rain on the glass, squeezed closer together |
| Compressor | "loud and silly, like a cartoon for kids" | A giraffe's neck growing into a washing line that a hippo pulls tight |

### What was measured

| Question | Result |
|---|---|
| Does the checker refuse bad faces? | All 12 broken examples refused, both good ones passed |
| Is the picture the same in another interpreter? | Four sampled frames of each face were identical, number for number, in V8 and QuickJS |
| Does a native painter match the browser? | One frame of each face, painted with Skia and Chromium: under 0.1% of pixels visibly differed |
| Can people drag, play, switch and undo? | Yes, in headless Chromium at laptop and phone size, with a stand-in for Claude |

### What it taught us

- **The ideas come from the plugin.** The three compressors share no subject, material or layout, and
  each still shows level, limit and squeeze.
- **Style repeats even when ideas don't.** Echo, wind and bell all came back as pale teal and cream
  illustrations with misty hills. Nobody asked for that. Each helper worked alone, so none could
  know. The engine should tell the model what has already been made and ask for a different kind of
  picture. The test page does this for new faces. Whether it is enough is untested.
- **Speed is the hardest limit.** In QuickJS a typical frame took 12 to 29 ms for five faces and 63 ms
  for the rain, against the 16.7 ms that 60 frames a second allows. With the drawing calls replaced by
  empty ones, the same faces took 1 to 13 ms. That suggests moving the drawing calls into native code
  is enough, but it is an estimate that leaves out the cost of the native work.
- **The checker must not depend on how busy the machine is.** Its first timing rule refused good faces
  while other work was running. It now uses a low percentile. Counting work would be better.

## 5. Bringing it into the plugin

- **Interpreter:** QuickJS-ng (MIT), with drawing, noise and fields in C++. The alternatives are a
  small language of our own, which models would write less well, and WebAssembly, which needs a
  compiler shipped with the app.
- **Painter:** Skia (BSD) is measured above and is a large dependency. ThorVG (MIT) is smaller and
  hasn't been tried. JUCE's own `Graphics` has no additive blending, so some faces would look wrong.
- **No web view**, so ADR-019 stands.
- **Threads:** faces run on their own thread and never on the audio thread. The audio thread writes a
  few sound measurements to a lock-free buffer. A late picture skips a frame, and sound never waits.
- **Safety:** a face is untrusted code. QuickJS can limit memory and stop a face that runs too long,
  but it is not a security wall: CVE-2025-69654 was a memory bug in it. Faces from strangers need a
  separate process, or must stay in a browser, until that is settled.
- **If a face fails**, the plugin shows today's plain controls. A face can never stop a plugin loading.
- **Saving:** the face's source and its seed go in the project. That changes the saved-project
  format, so it needs its own approval.

## 6. What research says

- **Ask for several ideas before choosing one.** Asking for five responses with probabilities, from
  the unlikely end, gave 1.6 to 2.1 times more diversity in creative writing than asking directly
  [1]. It wasn't tested on pictures. The guide borrows the idea: write five, skip the first thing that
  comes to mind, and pick the one where every control has a natural job.
- **Compile, repair, and fall back works for picture code.** AI Co-Artist has a model evolve graphics
  shaders and keeps the old one when repairs fail. In 25 minutes novices made 4.2 on average, against
  0.6 by hand [2].
- **Random changes can be made to look good on purpose.** Synplant's genes are scaled so that random
  changes still sound good, and its branches show how the sound can move [3]. That is the "broad"
  quality, built in.
- **Some links between sound and shape are shared.** In a study of 119 people, soft timbres went with
  round shapes and blue, green or light grey, and harsh ones with sharp shapes and red, yellow or dark
  grey. Pitch wasn't linked with height or colour [4]. Useful as a hint to the model, never as a rule.

1. Verbalized Sampling: <https://arxiv.org/abs/2510.01171>
2. AI Co-Artist: <https://arxiv.org/abs/2512.08951>
3. Synplant 2: <https://cdm.link/the-road-to-synplant-2/>, <https://cdm.link/synplant-2-hands-on/>
4. Adeli and others, 2014: <https://pmc.ncbi.nlm.nih.gov/articles/PMC4038957/>
5. WCAG 2.2: <https://www.w3.org/TR/WCAG22/>

## 7. The biggest risk

The helpers are stronger than the free models Incant uses by default, and each looked at its own
pictures and improved them over several rounds. **Whether a free model can write a good face is
untested.** If it can't, the choices are to let people use their own key for faces, to ship good faces
that a weaker model adapts, or to give weaker models a smaller language. The free provider quota is
the owner's to spend, so this test waits for their yes.

## 8. Order of work

Each step needs the owner's go-ahead.

1. **The owner rates the six faces.** If they don't feel right, change the engine or the guide before
   anything else.
2. **Try the free models** with the same guide and checker.
3. **Get sound measurements out of the audio thread** (PF-052). Any living face needs this.
4. **Try the native engine** in a small standalone program: QuickJS-ng with native drawing calls, and
   Skia against ThorVG. Carry on only if every test face holds 60 frames a second on the laptop.
5. **Write the ADR** that replaces ADR-044, and the saved-format change.
6. **Put it in the plugin**, with today's interface as the fallback.

## 9. Not checked

- Real phones and laptops, Safari, and the plugin itself.
- Motion. Helpers judged still pictures, so only a person can say whether a face moves well.
- Whether six faces say much about sixty. Sameness will show with numbers.
- Faces for plugins with many controls. The most here is eight.
- Windows, where fonts and graphics drivers differ.
