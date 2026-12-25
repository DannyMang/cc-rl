"""Tell the game's screens apart from a 960x600 frame by the colour of a few fixed regions."""
import numpy as np

SIZE = (600, 960)


def _mean(rgb, box):
    y0, y1, x0, x1 = box
    return rgb[y0:y1, x0:x1].reshape(-1, 3).mean(0)


def _near(rgb, box, colour, tol=22):
    return bool(np.abs(_mean(rgb, box) - colour).max() < tol)


TOP = (40, 44, 100, 860)
BOTTOM = (556, 560, 100, 860)
A_PROMPT = (520, 535, 128, 146)
PAUSE_TITLE = (100, 125, 385, 535)


def classify(rgb):
    """One of: loading, main, art, mode, chars, map, paused, confirm, hud, other."""
    if rgb.shape[:2] != SIZE:
        raise ValueError(f"expected a {SIZE} frame, got {rgb.shape[:2]}")
    top, bottom = _mean(rgb, TOP), _mean(rgb, BOTTOM)
    if np.abs(top - 91).max() < 12 and np.abs(bottom - 91).max() < 12:
        return "loading"
    if _near(rgb, (140, 150, 60, 120), (254, 152, 0), 12):
        return "main"
    if _near(rgb, BOTTOM, (212, 154, 87)):
        return "chars"
    if _near(rgb, TOP, (134, 123, 81)) and _near(rgb, BOTTOM, (134, 125, 82)):
        return "map"
    if _near(rgb, A_PROMPT, (149, 229, 124), 15):
        if _near(rgb, (100, 110, 20, 60), (135, 135, 120)):
            return "art"
        if _near(rgb, TOP, (20, 25, 27), 15):
            return "paused" if rgb[slice(*PAUSE_TITLE[:2]), slice(*PAUSE_TITLE[2:])].std() > 40 else "confirm"
        if _near(rgb, (520, 530, 300, 340), (152, 139, 102), 12):
            return "mode"
    if hud(rgb, 0) is not None:
        return "hud"
    return "other"


HUD_DX = (0, 213, 427, 640)
BAR = slice(156, 226)
OUTLINE = ((105, (60, 40, 41)), (109, (58, 36, 37)))
HP_ROW, MP_ROW = 101, 115
XP_LABEL = ((127, 168), (128, 162), (128, 168), (129, 162), (130, 162), (130, 168), (131, 162))


def hud_at(rgb, dx):
    """(health, magic) in 0..1 for a HUD whose bars start dx pixels right of player one's, else None."""
    cols = slice(BAR.start + dx, BAR.stop + dx)
    for row, colour in OUTLINE:
        if np.abs(rgb[row, cols].astype(int) - colour).max(1).mean() > 10:
            return None
    label = np.array([rgb[y, x + dx] for y, x in XP_LABEL]).astype(int)
    if (np.abs(label - (230, 147, 251)).max(1) < 30).sum() < len(XP_LABEL) - 1:
        return None
    hp = rgb[HP_ROW, cols].astype(int)
    mp = rgb[MP_ROW, cols].astype(int)
    red = (hp[:, 0] > 180) & (hp[:, 1] < 130) & (hp[:, 2] < 130)
    blue = (mp[:, 0] < 120) & (mp[:, 1] > 170) & (mp[:, 2] > 220)
    return float(red.mean()), float(blue.mean())


def hud(rgb, slot):
    """(health, magic) in 0..1 for a player slot, or None when that HUD is not on screen."""
    return hud_at(rgb, HUD_DX[slot])
