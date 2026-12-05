# Frame Buffer (Geode mod for Geometry Dash 2.2091)

Holds early clicks and releases until the frame-perfect moment. If you click a few frames early and clicking right then would crash you, the click goes through on the first frame where it doesn't. Releases work the same way in wave and ship: let go too early and you keep holding until the gap is cleared.

Built for **Geode 6.1.0** and **GD 2.2091** (Windows, macOS, iOS, Android).

## Build it on GitHub

1. Create a new repository on GitHub (it can be private).
2. Upload everything in this folder, including the hidden `.github` folder.
   If your upload skips `.github`, use **Add file → Create new file**, name it `.github/workflows/build.yml`, and paste in the contents of that file.
3. Open the **Actions** tab. The "Build Geode Mod" workflow starts on every push. You can also start it by hand with **Run workflow**.
4. When it finishes, about 10 minutes later, open the run and download the **Build Output** artifact. Unzip it to get `yourname.frame-buffer.geode`.

## Install

Put the `.geode` file in Geometry Dash's `geode/mods` folder and restart the game.

- Windows (Steam): right-click Geometry Dash → Manage → Browse local files → `geode/mods`
- Android: use the Geode launcher's mods folder

## Settings

Open the Geode menu, select Frame Buffer, then the settings button.

| Setting | Default | What it does |
|---|---|---|
| Buffer window (frames) | 6 | How early an input can be, 1 to 360 (1.5 s). 240 frames = 1 s. |
| Lookahead (frames) | 24 | How far ahead it checks for a crash after your input, 6 to 360 (1.5 s) |
| Match lookahead to your rhythm | on | Shortens the lookahead while you spam |
| Buffer early clicks in | cube, ship, UFO, wave, robot | Ball, spider and swing are experimental |
| Buffer early releases in | wave, ship | Robot is optional |
| Safe mode | on | Attempts where the buffer moved an input don't save |
| Show status label | off | Corner text: "ready" and frames held |

## Checking it works

Turn on **Show status label**. A few frames into a level it should read `Buffer: ready`. When it holds an input, it briefly shows `held 3f` or similar.

If it stays on `Buffer: syncing`, the mod's prediction doesn't match the game on your setup, and it won't hold anything. That's the safe fallback. Turn on **Debug logging**, play for a few seconds, and check the Geode log for "prediction off by" lines.

## Long windows and lookaheads

Both settings go up to 360 frames (1.5 seconds).

- **Buffer window:** a bigger window lets earlier inputs get moved. Searching it is spread over several frames, so the game doesn't freeze. If the search can't keep up, the input goes through normally.
- **Lookahead:** the check assumes you keep holding, or keep letting go, for the whole lookahead. A lookahead longer than your usual holds makes the buffer step in less often, not more, and costs more CPU on every click. Keep **Match lookahead to your rhythm** on; it treats the setting as a maximum.

## How it works

- On every jump press or release, the mod copies your player onto an invisible second player and runs it a few frames ahead with the game's own movement and collision code.
- If the input would crash you within the lookahead but the same input 1 to N frames later would not, it holds the input until that frame.
- Inputs are never dropped. When the window runs out, or no later frame helps, the input goes through as normal.
- The copy is checked against the real player every frame. Holding only happens after its predictions have matched for a while.
- Orbs, pads, portals, teleports and speed changes inside the lookahead make it leave the input alone.

## Files

- `src/Buffer.cpp`: input handling, the decision, settings, status label
- `src/Sim.cpp`: the invisible copy and the look-ahead simulation
- `src/SimGuards.cpp`: blocks every side effect the copy could have on the real level
- `src/SafeMode.cpp`: safe mode
- `src/CopyFields.inl`: player fields copied to the simulation, generated from the 2.2091 bindings
