# Calm Camera

A modern third-person camera for Ratchet & Clank on [OpenRAC](https://github.com/OpenRAC/OpenRAC), made against motion sickness.

- **Only the right stick turns it.** Running sideways no longer swings the view, and the camera stops when you let go, without swinging back.
- **Steady through attacks.** Wrench swings don't move it.
- **Ratchet keeps his place.** He stays in the middle of the lower third; running, he gets a little ahead and the camera catches up.
- **Steady through jumps.** It keeps its height while Ratchet jumps and eases to the new ground when he lands.
- **Smooth in water.** The same camera follows him into the water, afloat and diving, without changing view or crossing the surface back and forth.
- **Modern stick.** Turning builds up over a third of a second and stops at once.
- **Calm in tight places.** The distance and the height of the view belong to the place: in a corridor or a small room the camera settles nearer and a little higher, slowly, and stays so. Near a wall it comes nearer gradually, without climbing or tipping over, and your turn is never slowed down. Ratchet turns see-through when it is right behind him.
- **Calm falls.** When Ratchet drops past an edge, it stays up there and watches him go down.

## Needs

- Ratchet & Clank, **NTSC-U** disc (SCUS-97199). The PAL disc is not supported.
- A **Mac with Apple silicon**. There is no Windows, Linux, Android or Intel Mac version yet.
- OpenRAC with mod interface 1.42 or newer.
- **Modern Controls turned off.** Calm Camera handles the right stick itself, so the two conflict.

## Install

In the launcher, open **Mods**, choose **Add from a link** and paste `https://github.com/xaviervalette/calm-camera`. Changes to mods count from the next game start.

## Settings

| Setting | Default | |
|---|---|---|
| Calm Camera | on | Off: the game's own camera |
| Distance | 100 % | 100 is the game's own distance |
| Horizontal speed | 180 °/s | With the stick pushed fully |
| Vertical speed | 110 °/s | With the stick pushed fully |
| Steadiness | 100 % | How far Ratchet can move before the camera follows. 0 sticks to him |
| Steady jumps | on | Keeps the camera's height during jumps |

It is tuned for OpenRAC's Field of View at 90. The game's own invert options apply. First person, scenes, vehicles and magnetic ground keep the game's camera.

## Known limits

- In a corner, under a low ceiling or with his back to a wall, the camera still comes very near Ratchet.
- Some walls and posts of the game have no collision: the camera cannot know about them, and they may fill the picture for a moment.
- After a long fall past an edge, the view cuts to behind him once he has landed.
- Modern Controls' pause-menu slider and first-person aim speed are not replaced.
- Tested on a few levels only.

## Build

Needs CMake 3.20+, Ninja, a C++17 compiler and Python 3.

```sh
python3 tools/fetch_sdk.py
cmake -S . -B build -G Ninja
cmake --build build
```

## Credits and license

GPL-3.0-or-later ([LICENSE](LICENSE)). Game addresses and structure offsets come from the sources of OpenRAC's Keyboard and mouse, Modern Controls (Moritz Wallinger) and Lock-strafe (Keros), all GPL-3.0-or-later. The build workflow and `tools/fetch_sdk.py` are from OpenRAC's mod SDK (MIT).

Made with AI assistance (Claude). Not affiliated with Sony or Insomniac Games. It contains no game files.
