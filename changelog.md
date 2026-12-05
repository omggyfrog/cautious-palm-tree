# v1.1.0

- Buffer window and lookahead now go up to 360 frames (1.5 seconds)
- Long windows are searched a slice at a time, so big values don't freeze the game
- Faster search: each later frame costs one look-ahead instead of re-simulating the wait

# v1.0.0

- First version: early click buffering for all main gamemodes, and early release buffering for wave, ship and robot
- Buffer window slider (1 to 20 frames), lookahead setting with a rhythm-based auto mode
- Safe mode, status label and debug logging settings
