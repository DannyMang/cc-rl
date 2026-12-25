import gymnasium as gym
import numpy as np

from .game import BUTTON_BIT, Game, Pad
from .nav import to_level, to_map
from .screens import classify, hud

ACTION_BUTTONS = ("a", "b", "x", "y", "lb", "rb")
ACTION_TRIGGERS = ("lt", "rt")
ACTION_NVEC = (3, 3) + (2,) * (len(ACTION_BUTTONS) + len(ACTION_TRIGGERS))


def to_pad(action):
    """[x, y, a, b, x, y, lb, rb, lt, rt]: x/y are 0 left/up, 1 centre, 2 right/down; the rest 0 or 1."""
    pad = Pad(lx=float(action[0]) - 1, ly=float(action[1]) - 1)
    for i, name in enumerate(ACTION_BUTTONS):
        if action[2 + i]:
            pad.buttons |= BUTTON_BIT[name]
    pad.lt, pad.rt = (float(action[2 + len(ACTION_BUTTONS) + i]) for i in range(2))
    return pad


class CastleCrashersEnv(gym.Env):
    """One hidden copy of the game. Every player is driven by the action; nothing is rewarded by default.

    observation  uint8 RGB, 600x960 or `obs_size` (width, height)
    action       MultiDiscrete, shape (10,) for one player or (players, 10); see `to_pad`
    reward       reward_fn(previous_info, info), 0.0 when none is given
    terminated   the level ended (world map on screen) or every player's health bar is empty
    truncated    the game stopped answering and was relaunched (info["stalled"])
    info         health, magic (per player, 0..1, last seen), hud (bars on screen now), screen, frame

    reset() goes back through the world map inside the running game, so the save (XP, gold, unlocked levels,
    how far into a level you re-enter) carries over between episodes. hard_reset=True, or
    reset(options={"hard": True}), relaunches from the `save` folder instead (about 10 s).
    """

    metadata = {"render_modes": ["rgb_array"], "render_fps": 60}
    render_mode = "rgb_array"

    def __init__(self, players=1, frame_skip=4, obs_size=None, art="classic", save=None, reward_fn=None,
                 hidden=True, audio=False, hard_reset=False):
        self.players, self.frame_skip, self.obs_size, self.art, self.save = players, frame_skip, obs_size, art, save
        self.reward_fn, self.hidden, self.audio, self.hard_reset = reward_fn, hidden, audio, hard_reset
        w, h = obs_size or (960, 600)
        self.observation_space = gym.spaces.Box(0, 255, (h, w, 3), np.uint8)
        nvec = ACTION_NVEC if players == 1 else [ACTION_NVEC] * players
        self.action_space = gym.spaces.MultiDiscrete(nvec)
        self.game = None
        self._info = None

    def _obs(self):
        frame = self.game.frame
        return frame.small(self.obs_size) if self.obs_size else np.ascontiguousarray(frame.rgb)

    def _read_info(self):
        rgb = self.game.frame.rgb
        bars = [hud(rgb, i) for i in range(self.players)]
        prev = self._info
        health = [b[0] if b else (prev["health"][i] if prev else 1.0) for i, b in enumerate(bars)]
        magic = [b[1] if b else (prev["magic"][i] if prev else 1.0) for i, b in enumerate(bars)]
        return {"health": health, "magic": magic, "hud": all(b is not None for b in bars),
                "screen": classify(rgb), "frame": self.game.frame.index}

    def _launch(self):
        if self.game:
            self.game.close()
        self.game = Game(pads=self.players, hidden=self.hidden, audio=self.audio, save=self.save)
        to_level(self.game, self.art)

    def reset(self, *, seed=None, options=None):
        super().reset(seed=seed)
        hard = self.hard_reset or bool(options and options.get("hard"))
        if self.game is None or hard:
            self._launch()
        else:
            try:
                if classify(self.game.frame.rgb) == "hud":
                    to_map(self.game)
                to_level(self.game, self.art, max_frames=20000)
            except RuntimeError:
                self._launch()
        self._info = None
        self._info = self._read_info()
        return self._obs(), self._info

    def step(self, action):
        action = np.asarray(action).reshape(self.players, len(ACTION_NVEC))
        try:
            self.game.step([to_pad(a) for a in action], self.frame_skip)
        except RuntimeError:
            self._launch()
            self._info = None
            self._info = self._read_info()
            return self._obs(), 0.0, False, True, {**self._info, "stalled": True}
        prev, self._info = self._info, self._read_info()
        info = self._info
        terminated = info["screen"] == "map" or (info["hud"] and max(info["health"]) == 0.0)
        reward = float(self.reward_fn(prev, info)) if self.reward_fn else 0.0
        return self._obs(), reward, terminated, False, info

    def render(self):
        return np.ascontiguousarray(self.game.frame.rgb)

    def close(self):
        if self.game:
            self.game.close()
            self.game = None


def make_vec(n=6, **env_kwargs):
    """n games in separate processes behind one Gymnasium vector env (auto-resets finished episodes)."""
    return gym.vector.AsyncVectorEnv([lambda: CastleCrashersEnv(**env_kwargs) for _ in range(n)])
