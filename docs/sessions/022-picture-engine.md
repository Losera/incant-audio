# The picture engine

**Status: proposed.** A prototype exists outside the app, on a private page of the
owner's called "Incant picture engine". That page also holds the source of the engine, the faces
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
| `draw` | Flat shapes and type, tens of thousands of dots and lines, per-pixel shaders, pictures that remember their past, and lit 3D |

**The engine owns what must never go wrong.** It draws each control's ring, name and value, and
works out dragging. A control slides along a path, moves on a pad for two, or turns on the spot. On
large panels a face can ask for names to appear only on hover, and the person can show them all.

**It is deterministic.** Time moves in fixed steps of 1/60 s. Randomness and noise are seeded. A face
is given no clock, network, page or `Math.random`. The same project, controls, seed and sound give
the same list of drawing commands. Flat shapes also paint almost identically everywhere. Shaders and 3D
run on the graphics card, so their pixels can differ slightly from one device to another.

**Faces and painting are separate.** Each frame comes out as a plain list of numbers and strings.
A small painter turns the list into pixels. The browser and the plugin each need only their own
painter, and faces never touch a graphics library.

**Three ways to change a face:** drag its look sliders and colours, ask in words, or edit the code.
Earlier versions are kept.

## 3. What the checker refuses

- Faces that don't load, crash, never finish, draw nothing, or draw too much for smooth motion.
- Controls that are missing, off the stage, too close together, barely move, or drift with time or sound.
- Controls whose lowest and highest settings look the same, and faces that ignore the sound.
- Faces that miss their aim for how much is on the screen, from 1 (almost nothing) to 5 (immense).
- Faces that look too much like one already made, by colour, layout, line direction and fineness.
- Shaders that don't compile or take far too long.
- Faces whose most different settings look alike. This is the "broad" test.
- Large areas flashing more than three times a second, the WCAG 2.2 limit [5].

It can't judge whether a face is beautiful, original or right for the plugin. That is the owner's
call, like listening is for sound.

## 4. The first test: six faces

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

## 5. The second test: from almost nothing to immense

### What the owner said about the first set

They found the faces cute, unique and responsive, and also "all very similar in their stylization,
graphics, and complexity". Strange is a good direction, "but we want to have the capacity to both tackle
simple and unique and immensely complex". On the echo they added that the sound itself was too simple,
and that a plugin should appeal to a musician first, and also to agents.

### Why the first set looked alike

The engine and its instructions caused it, not chance:

- The guide asked for a real-world object with a natural job for every control, and for depth and
  light. It banned particles and neon. That leads to one kind of answer: an illustrated thing in a place.
- The only brushes were flat shapes, and the guide said to stay under 1,500 of them.
- The checker wanted every control to change at least 5% of the whole picture. That rules out both a nearly
  empty face and a dense one.
- Nobody chose the amount of detail, and no helper knew what the others were making.
- The plugins had three to eight controls.

### What changed

- **More brushes:** the shaders, memory, 3D and large swarms listed in section 2, and 15 typefaces.
- **A director first.** One helper proposes six directions for each plugin from unrelated worlds. Code
  then picks the combination that is furthest apart, and furthest from what already exists, on seven
  axes: kind, medium, viewpoint, ground, palette, structure and mood.
- **An aim for each face,** from 1 to 5, and a checker that judges the face against it.
- **Deeper sounds.** One request, "make my guitar answer itself", built with 2, 8 and 26 controls. One
  film synth, built with 4 and 48. Each has named sounds.

### What it made

Five helpers each wrote one face, given only the plugin, its direction, its aim and the guide.

| Plugin | Aim | Direction | How the controls live in it |
|---|---|---|---|
| Answer, 2 controls | 1 | Dark green rooms behind one another, lit through the doors | How deep the rooms are, and how many doors stand open |
| Answer, 8 controls | 3 | A page of bell-ringers' numerals | A blue line through the rows shows time, repeats and climb |
| Answer, 26 controls | 5 | A railway working graph of about 38,000 lines | 26 named rows, each running into the graph at the line it bends |
| Deep, 4 controls | 2 | One solid in white lines on flat blue | Ball to star, light, tilt and distance |
| Deep, 48 controls | 5 | A pixel dungeon of nine rooms | One room for each part of the synth, joined in signal order |

| Question | Result |
|---|---|
| Do they look alike? | The nearest pair scores 0.57 on the sameness measure. In the first set wind and bell score 0.39, and echo and wind 0.41. 0.50 is the limit |
| Does the checker catch bad faces? | 16 broken examples refused and 4 good ones passed. It now refuses the first echo, wind and bell faces as too alike |
| Same numbers in another interpreter? | Yes for the last of 45 frames of each face, in V8 and QuickJS |
| Fast enough in QuickJS? | Two are: 2 and 7 ms a frame. **Three aren't:** 20 ms for the four-control synth, 62 for the 48 controls and 81 for the 26. The limit is 16.7 |
| Does the page work? | Yes, in headless Chromium at laptop and phone size. There was no graphics card, so real speed is unknown |

### What it taught us

- **Choosing the direction first fixed the sameness,** at least across five faces.
- **The sameness measure is crude.** It leans on colour. One helper had to change its paper colour to get
  away from the bell, when the pages shared nothing else.
- **The two immense faces are far too slow for QuickJS as they stand.** They make few drawing calls and
  build long lists themselves, so native drawing calls probably won't be enough. The choices are to move that work into shaders, to run
  faces less often than the screen refreshes, or to use a faster interpreter.
- **The engine must guard its own inputs.** The page once sent a control value just below zero and a face
  stopped. The engine now limits every value to 0..1.
- **48 controls don't fit a phone.** Names are hidden there until a control is held.

## 6. The third test: starting from the owner's references

### Why there was a third set

The owner asked whether their references had been used. **They hadn't.** The helpers of the second set were
given only the plugin, a direction and the guide. The votes were kept out on purpose and nobody told the owner.
They liked that set and asked to see the references found and used, and for more breadth.

### What the owner said about the second set

| Face | Score | Belongs | Their words |
|---|---|---|---|
| Deep, 48 controls | 100% | 100% | "a wonderful example of something more complex but not really strange or unknown. We want both" |
| Deep, 4 controls | 96% | 100% | "visually great but should be more interesting and complex" |
| Answer, 2 controls | 86% | 78% | |
| Answer, 8 controls | 63% | 80% | "good concepts musically but I'm not sure if the visuals are entirely there" |
| Answer, 26 controls | 37% | 37% | Too busy, "but still a really really cool concept" |

On the owner's laptop the second set ran at 46 to 57 pictures a second, at full detail, on a stage 780 pixels wide.

### What the votes teach

- References marked "Too busy" average 45%, and the rest 79%. It is the most costly fault.
- "Feels alive", "Shapes" and "Clear" go with high scores.
- Many favourites have one living form at the centre that is the sound, with calm groups of controls around it.
- Ink-on-paper charts and pages of text scored lowest among our own faces.

### What changed

- **The director starts from the votes.** Each of its six directions names two or three references, their
  percentages, and the idea it takes from each. It takes ideas and never a look.
- **The pick weighs strangeness, beauty and how much the owner liked the references**, as well as distance. The
  program's own first pick was varied but safe, so the final six were chosen by hand from its strongest sets.
- **The page shows the trail** under each new face: the references, what it learned, and all six ideas.
- **Six new plugins** of kinds the first sets lacked.

| Plugin | Controls | Picture | Learned from |
|---|---|---|---|
| Choir, a voice synth | 6 | Looking out through a singer's mouth at others singing back | CUBE 95%, Pro-Q 4 90% |
| Breathing space, a reverb with lungs | 10 | A deep rug with something large asleep under it | Portal 74%, CHOW Matrix 91%, Synplant 2 100% |
| Burn, a three-band distortion | 17 | Solid words, BOOM CRACK TSS, that melt, fold, crumble and split | Mishby 88%, CUBE 95% |
| Struck, a modal instrument | 19 | Five gloves round one unnamed object, one finger for each control | Mishby 88%, Synplant 2 100%, Serum 2 100% |
| Swarm, a granular cloud | 14 | A grand piano made of beetles that take off as it plays | Vital 91%, Synplant 2 100%, CHOW Matrix 91% |
| Pulse, a rhythm that rewrites itself | 33 | Six stained cells under a lens, whose hairs are the hits | Synplant 2 100%, CHOW Matrix 91%, Portal 74% |

| Question | Result |
|---|---|
| Do they pass the checker? | All six, after the changes below |
| Do they look alike? | Each is at least 0.51 from every older face. Among themselves the nearest pair is 0.44, the rug and the mouth, which share reds. **The checker compares only with finished sets, so it missed this** |
| Fast enough in QuickJS? | Four are: 4 to 11 ms a frame. Two aren't: 43 ms for Pulse and 87 for Swarm |
| Same numbers in V8 and QuickJS? | Yes, all six |
| Does the page work? | Yes, in headless Chromium at laptop and phone size |

### What it taught us

- **One of our own rules was making faces busy.** The checker asked for detail over 85% of an "immense" face, so two helpers
  filled quiet backgrounds with pattern. The limit is now 50%, and 35% for a full one, and both backgrounds are calm.
- **A colour change fixes a whole set.** Four of the six came back pink, wine or plum. Two were recoloured afterwards.
  The next set needs its palettes chosen together, before anyone draws.
- **The sameness measure is still crude.** It called a beetle piano too much like a page of numerals because
  both were pale.
- **The flash limit earns its place.** Three recolourings of the rug were refused for flashing at the wildest setting.
- **Helpers asked for** the pointer's position, so that hovering can show a group, and for edge smoothing in shaders.

### Open source worth knowing

Ideas can come from any of these. Code can be reused with credit from MIT and BSD projects. GPL and AGPL code
can't go into an engine we want to keep MIT. No code from any of them has been used.

| Project | Licence | Why |
|---|---|---|
| [Lenia](https://github.com/Chakazul/Lenia) | MIT | Smooth artificial life |
| [Particle Life](https://github.com/hunar4321/particle-life) | MIT | Cells and flocks from simple attraction |
| [reaction-diffusion-webgl](https://github.com/piellardj/reaction-diffusion-webgl) | MIT | Spots, coral and mazes that never settle |
| [WebGL Fluid Simulation](https://github.com/PavelDoGreat/WebGL-Fluid-Simulation) | MIT | A liquid screen |
| [Butterchurn](https://github.com/jberg/butterchurn) | MIT | Milkdrop, where each picture feeds the next |
| [Orca](https://github.com/hundredrabbits/Orca) | MIT | A strict small world that makes music |
| [CHOW Matrix](https://github.com/Chowdhury-DSP/ChowMatrix) | BSD-3 | A delay that is a tree |
| [Vital](https://github.com/mtytel/vital), [RipplerX](https://github.com/tiagolr/ripplerx), [Particles](https://github.com/vitling/particles) | GPL-3.0 | A full synth, struck objects, and colliding notes |
| [Hydra](https://github.com/hydra-synth/hydra) | AGPL-3.0 | Live-coded video feedback |

## 7. Bringing it into the plugin

- **Interpreter:** QuickJS-ng (MIT), with drawing, noise and fields in C++. The alternatives are a
  small language of our own, which models would write less well, and WebAssembly, which needs a
  compiler shipped with the app.
- **Painter:** Skia (BSD) is measured above and is a large dependency. ThorVG (MIT) is smaller and
  hasn't been tried. JUCE's own `Graphics` has no additive blending, so some faces would look wrong.
- **Shaders and 3D:** the browser runs these in WebGL 2. In the plugin they need OpenGL, or a layer such
  as ANGLE that provides the same thing on each system. Neither has been tried. Hosts that don't allow a
  graphics context, or machines without one, would need a flat version or today's plain controls.
- **No web view**, so ADR-019 stands.
- **Threads:** faces run on their own thread and never on the audio thread. The audio thread writes a
  few sound measurements to a lock-free buffer. A late picture skips a frame, and sound never waits.
- **Safety:** a face is untrusted code. QuickJS can limit memory and stop a face that runs too long,
  but it is not a security wall: CVE-2025-69654 was a memory bug in it. Faces from strangers need a
  separate process, or must stay in a browser, until that is settled.
- **If a face fails**, the plugin shows today's plain controls. A face can never stop a plugin loading.
- **Saving:** the face's source and its seed go in the project. That changes the saved-project
  format, so it needs its own approval.

## 8. What research says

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

## 9. The biggest risk

The helpers are stronger than the free models Incant uses by default, and each looked at its own
pictures and improved them over several rounds. **Whether a free model can write a good face is
untested.** If it can't, the choices are to let people use their own key for faces, to ship good faces
that a weaker model adapts, or to give weaker models a smaller language. The free provider quota is
the owner's to spend, so this test waits for their yes.

## 10. Order of work

Each step needs the owner's go-ahead.

1. **The owner rates the third set.** If they don't feel right, change the engine or the guide before
   anything else.
2. **Try the free models** with the same guide and checker.
3. **Get sound measurements out of the audio thread** (PF-052). Any living face needs this.
4. **Try the native engine** in a small standalone program: QuickJS-ng with native drawing calls, and
   Skia against ThorVG. Carry on only if every test face holds 60 frames a second on the laptop.
5. **Write the ADR** that replaces ADR-044, and the saved-format change.
6. **Put it in the plugin**, with today's interface as the fallback.

## 11. Not checked

- Real phones, Safari, and the plugin itself. The third set hasn't run on a real graphics card yet.
- Motion. Helpers judged still pictures, so only a person can say whether a face moves well.
- Whether seventeen faces say much about sixty. Sameness will show with numbers.
- Whether a musician finds a control quickly among 26, 33 or 48. Only people can answer that.
- Windows, where fonts and graphics drivers differ.
