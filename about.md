# Frame Buffer

Holds early clicks and releases until the frame-perfect moment.

## What it does

- **Early click:** if you click a few frames before a frame-perfect, and clicking right then would crash you, the click is held and goes through on the first frame where it doesn't.
- **Early release (wave and ship):** if you let go too early, you keep holding until the gap is cleared, then the release goes through.
- **Buffer window:** how many frames early an input can be, from 1 up to 360 (1.5 seconds). One frame is one physics step, 1/240 of a second at normal speed.

Inputs are never dropped. If no later frame works, or the window runs out, your input goes through as normal.

## How it decides

When you click or release, the mod runs your player forward a few frames on an invisible copy using the game's own movement and collision code. It only holds the input if doing it now would crash you within the lookahead, and the same input a little later would not.

The copy is checked against the real game every frame. The buffer only steps in once those predictions have matched for a while, so it pauses on its own near things it can't predict well, like moving objects.

## Settings

- **Lookahead:** how far ahead it checks for a crash after your input, up to 360 frames (1.5 seconds). The check assumes you keep holding the whole time, so longer isn't always better. **Match lookahead to your rhythm** shortens it while you spam and treats the setting as a maximum.
- **Buffer early clicks in / early releases in:** pick the gamemodes.
- **Safe mode** (on by default): attempts where the buffer moved an input don't save progress or completions. Attempts where it never stepped in save normally.
- **Show status label:** corner text for testing that shows "ready" and how many frames the last input was held.

## Limits

- Orbs, pads, portals, teleports and speed changes inside the lookahead make it leave the input alone.
- Moving hazards can throw predictions off. The buffer pauses until they match again.
- Ball, spider and swing are experimental and off by default.
