# Architecture direction, agreed in conversation on 2026-12-30

What the owner and an agent worked out about where Incant Audio's architecture is going, saved so
it doesn't live only in a chat. It is a record of that day. Later plans link here instead of
editing it.

**It changes no decision.** Accepted ADRs, `LICENSE` and the saved-project format stand until the
owner approves each change. Each item is marked **agreed** (the owner said so), **proposed** (an
agent's design the owner has seen but not approved), or **open**.

## 1. What decides between designs

**Agreed.** In the owner's words: "Incant Audio first", "feeling first", "general appeal first".

- **Incant Audio first.** It has its own character, and isn't bent to suit one group.
- **Feeling first.** Feeling means finishing a session believing "I made this, I understand it, and
  I got better at it." When two designs are technically equal, the one that scores better on this wins.
- **General appeal first.** Musicians, artists, developers and beginners start on the same screen.
  No separate editions.

Two rules follow. Everything is fully usable without AI, and AI offers while the person decides.

## 2. The whole app

**Proposed.** The person and an AI agent use the same commands, so neither can do something the
other can't see or undo.

| Part | Its job | Today |
|---|---|---|
| Commands | One set of actions for a person, an agent, a website or a wrapper | New |
| Maker | Turns words into sound code, and into a face | Sound works. Faces are limited to a few layouts |
| Checker | Refuses anything broken before the person gets it | Works for sound. Nothing checks faces for quality |
| Project | Holds the blocks and every version | One plugin per project |
| Sound engine | Plays it. Never waits for anything else | Works |
| Picture engine | Draws faces and moving visuals | New |

The plugin, a browser and an agent are three equal doors to one project file.

**Laptop first, agreed.** The laptop is the main machine. Phones should work too, as an extra.

## 3. Blocks

**The idea is agreed, the design is proposed.** Prompt blocks replace the empty text box, a little
like Max for Live. A block holds its words, its source (Faust for sound, a face program for
pictures), its channels and controls, and where it came from. Ordinary code joins the blocks. The
model edits one block at a time, and every change can be undone.

Checked on this date:

- Wrapping patches in `environment { }` and joining them with `:` worked for chains of two and four.
  Joining a mono patch to a stereo one failed until an adapter was added, so each block has to
  declare its channel count.
- `@grame/faustwasm` 0.25.3 compiled and rendered the repo's 29 `.dsp` files under Node. Whether
  that matches the native sound has not been measured.

## 4. Pictures: an engine, not a set of faces

**Agreed.** In the owner's words: "What we want is a graphics engine. Something that creates
creative plugin visuals according to what the plugin is, and user input itself. In this case all
faces should be unique."

- The AI writes a small picture program for each plugin, as it writes Faust for the sound. There are
  no templates to choose from.
- The program reads the plugin and the person's words. The engine draws it live from the sound and
  the controls.
- It is deterministic: the same project, controls, clock, seed and sound give the same picture. No
  model runs while it draws.
- A checker rejects weak faces.
- People can change a face by hand, by asking, and in code.

**What a good face has.** Three things, read from the owner's ratings and their own words. The
reading itself is still for them to confirm.

1. **Unique.** One idea you haven't seen before.
2. **Simple.** You know what to touch.
3. **Broad.** One look shows that it can go to many different places, because the picture changes
   shape as the sound changes.

Synplant 2 (100%) has all three. The owner prizes Dream Eater for its uniqueness and rated it 33%
because "I don't really get breadth from it".

The design, the evidence and the test are in `docs/sessions/022-picture-engine.md`.

## 5. Agents as fellow musicians

**The add-on is agreed, its form is open.** Agents may play in real time, alone or with people. The
owner hasn't settled what it should feel like, and "conducting" is not the answer. Rough versions
decide it.

**Agreed, what an agent needs:** a sense of the room, a reaction from the others, permission to be
quiet, and mistakes that can't stop the music.

**Proposed, because a model takes seconds and a beat takes half of one:**

| Layer | Who | How often it changes |
|---|---|---|
| Sound | The engine | Every sample |
| Notes | Patterns in ordinary code, with seeded randomness | Every beat |
| Players | Small agents preparing the next phrase early | Every few bars |
| Direction | Whoever leads at that moment, or nobody | Any time |

Everyone shares one clock and one score. If an agent is late, its last idea keeps playing.

What the core design must leave room for: a clock (the host reads none today), several parts at
once, changes that land on a musical boundary, and a saved seed.

## 6. Open source

**Agreed as a planning direction only.** This is not legal advice.

| GPLv3 | MIT |
|---|---|
| The plugin and standalone app | The block file format |
| The website (AGPLv3 is an open question) | The agent tools and the wrapper kit |
| Prompts and generation code | The engine that plays blocks, its loudness protection, and the picture player |
| | Starter blocks |

What people make belongs to them. The players are MIT because a product someone sells has to be able
to play a block, so they can't contain code from the GPL side or from GPL libraries.

## 7. Staying reliable

**Agreed.** The core loops should never fail, and that work comes before new features. Bugs are
reported reliably and turned into draft fixes. Pull requests #159, #160 and #162 to #167 did this.
Nothing merges without the owner.

## 8. The owner's understanding of the code

**Agreed.** Learning happens only when the owner asks, for example by typing `/orient` after time
away. It never interrupts work or holds up a merge. Pull request #161 has it, with a map of the
app's parts.

## 9. References

**Agreed.** The owner rates references with a percentage, quick reasons, and their own words, which
count most. Strange and unique plugins come first. Serum and Vital are the bar for being easy to
use. Learn principles from them, and never copy a look. This repo is public, so link to other
people's pictures instead of storing them.

## 10. Decisions this will reopen

Each one needs the owner's yes, with the exact new wording.

| Decision | What would change |
|---|---|
| ADR-044 (proposed) | It has the model choose from parts we designed. The direction above has the model write the picture. |
| ADR-024, ADR-035, ADR-041 | The face format, and the planned list of motifs |
| ADR-019 (accepted) | Nothing, if faces are drawn natively. Reopened only by a web view inside the plugin. |
| ADR-002 (accepted) | Nothing. A project file may hold Faust source, but must not replace it. |
| ADR-004 | A chain of blocks can run out of the 64 slots |
| ADR-026 (proposed) | Sample playback, for drum and sampler blocks |
| The saved-project format | Blocks and faces have to be saved, and old projects must still open |
| `LICENSE` | It is proprietary today |

PF-052 comes before any face in the plugin can follow the sound: meter values never reach the
interface, and there is no audio tap for pictures.

## 11. Still open

- What the agents add-on should feel like.
- Who pays for generation on a website. The suggested default is nobody: your own key, a free
  provider, or a local model.
- Blocks in a chain first, or free wiring first.
- Which of three interfaces to build: a rack, a canvas, or a stage.
