# ccrl

Castle Crashers (Steam, macOS build) as a Gymnasium environment.

A small library (`shim/shim.c`) is injected into the game process. It gives the game virtual controllers,
copies each rendered frame into shared memory, and makes the game wait for the next action, so one env step is
exactly `frame_skip` game frames and the game runs as fast as the machine renders. The window is hidden, the
game is muted, and it never reads the real mouse, keyboard or controllers.

Saves, settings, stats and achievements are redirected into a per-run sandbox folder. The real Steam save is not
read or written.

## Setup

Steam must be running and own the game.

    ./shim/build.sh        # needs Xcode command line tools
    uv sync

## Use

```python
from ccrl import CastleCrashersEnv

env = CastleCrashersEnv(players=2, frame_skip=4, obs_size=(160, 100), reward_fn=my_reward)
obs, info = env.reset()
obs, reward, terminated, truncated, info = env.step(env.action_space.sample())
```

| | |
|---|---|
| observation | uint8 RGB, 600x960, or `obs_size=(width, height)` |
| action | per player `[x, y, a, b, x, y, lb, rb, lt, rt]`; x/y are 0/1/2 = left-or-up / centre / right-or-down, the rest 0/1 |
| reward | `reward_fn(previous_info, info)`; 0.0 if none is given |
| terminated | world map on screen (died or finished the level), or every health bar empty |
| truncated | the game stopped answering and was relaunched |
| info | `health`, `magic` per player (0..1, read from the HUD), `hud`, `screen`, `frame` |

`reset()` returns to the world map inside the running game and re-enters the level (about 1 s). The save carries
over between those resets: XP, gold, unlocked levels, and how far into a level you re-enter. For identical starts
use `hard_reset=True` or `reset(options={"hard": True})`, which relaunches from the `save=` folder (about 10 s).
`save=` is a folder holding a `cc_save.dat`; without it every launch is a new game at Home Castle.

For anything the env does not cover, `ccrl.Game` is the raw interface: `step(pads, repeat)` returns a frame,
and `Pad` has every button and axis.

## Scripts

    uv run python scripts/random_rollout.py 2 3000        # players, steps
    uv run python scripts/bench_parallel.py 4 2000        # instances, steps each
    uv run python scripts/drive.py serve /tmp/cc          # then: drive.py send /tmp/cc "x 4; wait 30; shot a"
    uv run python scripts/play.py                         # visible, real time, you + the policy

## Many games at once

```python
from ccrl import make_vec

envs = make_vec(6, players=2, obs_size=(160, 100), reward_fn=my_reward)   # Gymnasium AsyncVectorEnv
obs, info = envs.reset()                                                  # obs: (6, 100, 160, 3) uint8
```

Six is the ceiling on an 8 GB, 8-core Apple Silicon laptop: eight games are slower in total than six.

## Measured on that laptop (two players, frame skip 4, 160x100 observations, random actions)

| games | env steps/s | game time |
|---|---|---|
| 1 | 334 | 22x real time |
| 4 (vector env) | 708 | 47x |
| 6 (vector env) | 906 | 60x |

Cold launch to first observation is about 10 s for one game and about 25 s when six start together.
Frames between observations are simulated but not drawn (`CCRL_SKIPDRAW=0` turns that off).

## Not done

- **Modal.** Rollouts cannot run there as things stand. Modal runs Linux containers; the game ships for macOS
  and Windows only, and it exits at launch with "Steam failed to Initialize" when no logged-in Steam client is
  running. A container would need the Windows build under Wine, this shim ported to a Windows DLL, software
  rendering, and a Steam client signed in to the owning account in every container.
- **Fresh art style.** Screen detection and the HUD reader are calibrated on the Classic art at 960x600.
  `art="fresh"` picks Fresh at the prompt but the detectors have not been checked against it.
- **XP and gold** are not read. Health and magic are.
- **Players 3 and 4.** Their HUD positions are extrapolated from players 1 and 2.
- **`scripts/play.py`** has only been exercised with a hidden window.
