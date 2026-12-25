"""Poke at the game by hand.

    drive.py serve DIR [--visible]      start a game, wait for commands
    drive.py send DIR "a 4; wait 60; left 30; shot title"

Each command is BUTTONS FRAMES (buttons joined with +, `wait` for none, lx=-1 style axes allowed).
`shot NAME` writes DIR/NAME.png, `film NAME COUNT EVERY [BUTTONS]` a contact sheet, `quit` stops the server. A shot is always taken at the end as DIR/last.png.
"""
import os
import sys
from pathlib import Path

from PIL import Image

from ccrl.game import BUTTON_BIT, Game, Pad


def parse(token):
    pad = Pad()
    for part in token.split("+"):
        if part == "wait":
            continue
        if "=" in part:
            k, v = part.split("=")
            setattr(pad, k, float(v))
        else:
            pad.buttons |= BUTTON_BIT[part]
    return pad


def film(g, path, count, every, pads):
    """Step count*every frames holding pads, save a contact sheet of every `every`th frame."""
    cols = 4
    tiles = [Image.fromarray(g.step(pads, every).rgb).resize((320, 200)) for _ in range(count)]
    sheet = Image.new("RGB", (cols * 320, -(-count // cols) * 200))
    for i, t in enumerate(tiles):
        sheet.paste(t, (i % cols * 320, i // cols * 200))
    sheet.save(path)


def serve(d, visible):
    d.mkdir(parents=True, exist_ok=True)
    fifo = d / "cmd"
    if not fifo.exists():
        os.mkfifo(fifo)
    with Game(hidden=not visible, pads=int(os.environ.get("PADS", "1"))) as g:
        print("ready", g.run_dir, flush=True)
        while True:
            line = fifo.read_text().strip()
            for cmd in filter(None, (c.strip() for c in line.split(";"))):
                words = cmd.split()
                if words[0] == "quit":
                    return
                if words[0] == "shot":
                    Image.fromarray(g.frame.rgb).save(d / f"{words[1]}.png")
                    continue
                if words[0] == "film":
                    film(g, d / f"{words[1]}.png", int(words[2]), int(words[3]), [parse(w) for w in words[4:]])
                    continue
                pads = [parse(w) for w in words[:-1]]
                g.step(pads, int(words[-1]))
            Image.fromarray(g.frame.rgb).save(d / "last.png")
            (d / "done").write_text(str(g.frame.index))


if __name__ == "__main__":
    d = Path(sys.argv[2])
    if sys.argv[1] == "serve":
        serve(d, "--visible" in sys.argv)
    else:
        done = d / "done"
        done.unlink(missing_ok=True)
        (d / "cmd").write_text(sys.argv[3])
        while not done.exists() and "quit" not in sys.argv[3]:
            pass
        print("frame", done.read_text() if done.exists() else "-")
