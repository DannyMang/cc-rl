"""Play alongside the policy: a visible, real-time game where you are player one and a virtual pad is the bot.

    uv run python scripts/play.py

You drive the menus with your keyboard or controller. At character select the bot presses A twice to join.
Swap `policy` for your model: it gets a 600x960 RGB frame and returns a Pad.
"""
import time

import numpy as np
from PIL import Image

from ccrl import Game, Pad
from ccrl.screens import SIZE, classify


def policy(rgb):
    return Pad.of("x") if np.random.rand() < 0.2 else Pad(lx=float(np.random.choice([-1, 0, 1])))


def canonical(rgb):
    if rgb.shape[:2] == SIZE:
        return rgb
    return np.asarray(Image.fromarray(rgb).resize(SIZE[::-1], Image.BILINEAR))


with Game(sync=False, hidden=False, audio=True, isolate_pads=False, pads=1) as g:
    joined = False
    while g.proc.poll() is None:
        rgb = canonical(g.latest().rgb)
        screen = classify(rgb)
        if screen == "chars" and not joined:
            for _ in range(2):
                g.act([Pad.of("a")])
                time.sleep(0.1)
                g.act([Pad()])
                time.sleep(0.6)
            joined = True
        elif screen == "hud":
            g.act([policy(rgb)])
        else:
            g.act([Pad()])
            joined = joined and screen != "main"
        time.sleep(1 / 30)
