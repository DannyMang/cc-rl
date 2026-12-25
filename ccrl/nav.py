"""Scripted button presses that take the game from wherever it is into a level."""
from .game import Pad
from .screens import classify

TAP, GAP = 4, 26
UNKNOWN_PATIENCE = 2500


def tap(game, pads, gap=GAP):
    game.step(pads, TAP)
    return game.step((), gap)


def to_level(game, art="classic", max_frames=30000, log=False):
    """Press through boot, menus, character select and the map until the in-level HUD shows."""
    n = game.pads
    start = game.frame.index
    seen = []
    in_menus = False
    last_known = start
    while game.frame.index - start < max_frames:
        screen = classify(game.frame.rgb)
        if not seen or seen[-1] != screen:
            seen.append(screen)
            if log:
                print(f"[nav] frame {game.frame.index}: {screen}", flush=True)
        if screen == "hud":
            return seen
        if screen == "loading":
            game.step((), 10)
        elif screen == "art":
            tap(game, [Pad.of("left" if art == "classic" else "right")])
            tap(game, [Pad.of("a")], 60)
        elif screen == "chars":
            tap(game, [Pad.of("a")] * n, 40)
        elif screen in ("main", "mode", "map", "paused", "confirm"):
            tap(game, [Pad.of("a")], 60)
        elif in_menus and game.frame.index - last_known < UNKNOWN_PATIENCE:
            game.step((), 20)
        else:
            tap(game, [Pad.of("start")])
        if screen != "other":
            last_known = game.frame.index
        in_menus = in_menus or screen not in ("other", "loading")
    raise RuntimeError(f"never reached a level; screens seen: {seen}")


def to_map(game):
    """From inside a level: pause, exit to map, confirm."""
    tap(game, [Pad.of("start")], 40)
    if classify(game.frame.rgb) != "paused":
        return False
    for _ in range(4):
        tap(game, [Pad.of("down")], 8)
    tap(game, [Pad.of("a")], 40)
    tap(game, [Pad.of("down")], 8)
    tap(game, [Pad.of("a")], 40)
    for _ in range(60):
        if classify(game.frame.rgb) == "map":
            return True
        game.step((), 10)
    return False
