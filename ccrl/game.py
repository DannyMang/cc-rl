import mmap
import os
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SHIM = ROOT / "shim" / "libccshim.dylib"
APP = Path(
    os.environ.get(
        "CC_APP",
        Path.home() / "Library/Application Support/Steam/steamapps/common/CastleCrashers/Castle Crashers.app",
    )
)
STEAM_APP_ID = "204360"

MAGIC = 0x4C524343
MAX_PADS = 4
FRAME = struct.Struct("<IIIIQQ")
HEAD = struct.Struct("<IIII")
PAD = struct.Struct("<6hI")
CMD_STEP, CMD_QUIT = 0, 1

BUTTONS = ("a", "b", "x", "y", "back", "guide", "start", "lstick", "rstick", "lb", "rb", "up", "down", "left", "right")
BUTTON_BIT = {name: 1 << i for i, name in enumerate(BUTTONS)}
AXIS_MAX = 32767


@dataclass
class Pad:
    lx: float = 0.0
    ly: float = 0.0
    rx: float = 0.0
    ry: float = 0.0
    lt: float = 0.0
    rt: float = 0.0
    buttons: int = 0

    @classmethod
    def of(cls, *names, lx=0.0, ly=0.0, lt=0.0, rt=0.0):
        bits = 0
        for n in names:
            bits |= BUTTON_BIT[n]
        return cls(lx=lx, ly=ly, lt=lt, rt=rt, buttons=bits)

    def pack(self):
        stick = [int(np.clip(v, -1, 1) * AXIS_MAX) for v in (self.lx, self.ly, self.rx, self.ry)]
        trig = [int(np.clip(v, 0, 1) * 65535) - 32768 for v in (self.lt, self.rt)]
        return PAD.pack(*stick, *trig, self.buttons)


@dataclass
class Frame:
    """`raw` is the game's own buffer (RGBA, bottom row first) and is overwritten two steps later."""

    raw: np.ndarray
    index: int
    game_ns: int

    @property
    def rgb(self):
        """Top-down RGB view of `raw`, no copy. Copy it if you keep it past the next step."""
        return self.raw[::-1, :, :3]

    def small(self, size):
        """Box-downscaled RGB copy at (width, height)."""
        h, w = self.raw.shape[:2]
        img = Image.frombuffer("RGBX", (w, h), self.raw, "raw", "RGBX", 0, -1)
        if w % size[0] == 0 and h % size[1] == 0 and w // size[0] == h // size[1]:
            img = img.reduce(w // size[0])
        else:
            img = img.resize(size, Image.BOX)
        return np.asarray(img.convert("RGB"))


@dataclass
class Game:
    width: int = 640
    height: int = 360
    pads: int = 1
    sync: bool = True
    hidden: bool = True
    audio: bool = False
    isolate_pads: bool = True
    save: Path | None = None
    boot_timeout: float = 90.0
    step_timeout: float = 60.0
    run_dir: Path = field(init=False)

    def __post_init__(self):
        self.run_dir = Path(tempfile.mkdtemp(prefix="ccrl-"))
        (self.run_dir / "save").mkdir()
        if self.save:
            shutil.copytree(self.save, self.run_dir / "save", dirs_exist_ok=True)
        (self.run_dir / "save" / "settings.ini").write_text(
            f"[video]\nwidth = {self.width}\nheight = {self.height}\nfullscreen = false\nletterbox = true\n"
            "vsync = false\nmaxframerate = 0\ntex_quality = 1\n\n[voice]\nenabled = false\nptt = true\nkey = 84\n"
        )
        self._listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._listener.bind(str(self.run_dir / "ctl.sock"))
        self._listener.listen(1)
        self._listener.settimeout(1.0)

        env = dict(os.environ)
        env.update(
            DYLD_INSERT_LIBRARIES=str(SHIM),
            CCRL_DIR=str(self.run_dir),
            CCRL_SYNC=str(int(self.sync)),
            CCRL_HIDDEN=str(int(self.hidden)),
            CCRL_PADS=str(self.pads),
            SteamAppId=STEAM_APP_ID,
            SteamGameId=STEAM_APP_ID,
        )
        if self.hidden:
            env["SDL_MAC_BACKGROUND_APP"] = "1"
        if self.isolate_pads:
            env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0xCC00/0x0001"
        args = [str(APP / "Contents/MacOS/Castle Crashers"), "-window", "-width", str(self.width),
                "-height", str(self.height), "-nopausewhenfocuslost"]
        if not self.audio:
            args.append("-noaudio")
        self._out = open(self.run_dir / "game.out", "wb")
        self.proc = subprocess.Popen(args, env=env, cwd=APP / "Contents/Resources",
                                     stdout=self._out, stderr=subprocess.STDOUT)
        self._sock = None
        self._failed = False
        deadline = time.monotonic() + self.boot_timeout
        while self._sock is None:
            try:
                self._sock, _ = self._listener.accept()
            except TimeoutError:
                if self.proc.poll() is not None or time.monotonic() > deadline:
                    self._failed = True
                    self.close()
                    raise RuntimeError(f"game never connected; see {self.run_dir}/shim.log and game.out")
        self._sock.settimeout(self.step_timeout if self.sync else None)
        self._map = None
        self._shape = None
        self.frame = self._read()

    def _recv(self, n):
        buf = bytearray()
        while len(buf) < n:
            try:
                chunk = self._sock.recv(n - len(buf))
            except TimeoutError:
                self._failed = True
                raise RuntimeError(f"game stalled for {self.step_timeout:.0f}s; see {self.run_dir}/shim.log")
            if not chunk:
                self._failed = True
                raise RuntimeError(f"game exited (code {self.proc.poll()}); see {self.run_dir}/shim.log")
            buf += chunk
        return bytes(buf)

    def _read(self):
        magic, slot, w, h, index, game_ns = FRAME.unpack(self._recv(FRAME.size))
        assert magic == MAGIC
        if not w:
            return Frame(np.zeros((self.height, self.width, 4), np.uint8), index, game_ns)
        if self._shape != (w, h):
            f = open(self.run_dir / "frame.bin", "rb")
            self._map = mmap.mmap(f.fileno(), w * h * 8, prot=mmap.PROT_READ)
            f.close()
            self._shape = (w, h)
        assert self._map is not None
        px = np.frombuffer(self._map, np.uint8, w * h * 4, slot * w * h * 4).reshape(h, w, 4)
        return Frame(px, index, game_ns)

    def _send(self, cmd, pads, repeat):
        pads = list(pads) + [Pad()] * (MAX_PADS - len(pads))
        self._sock.sendall(HEAD.pack(MAGIC, cmd, repeat, 0) + b"".join(p.pack() for p in pads))

    def step(self, pads=(), repeat=1):
        """Hold `pads` for `repeat` game frames, return the frame after them."""
        self._send(CMD_STEP, pads, repeat)
        self.frame = self._read()
        return self.frame

    def act(self, pads=()):
        """Realtime mode: set the pads without waiting for a frame."""
        self._send(CMD_STEP, pads, 1)

    def latest(self):
        """Realtime mode: drain to the newest frame the game has sent."""
        for _ in range(240):
            if not select.select([self._sock], [], [], 0)[0]:
                break
            self.frame = self._read()
        return self.frame

    def close(self):
        try:
            if getattr(self, "_sock", None):
                self._send(CMD_QUIT, (), 0)
                self._sock.close()
        except OSError:
            pass
        self._listener.close()
        if self.proc.poll() is None:
            try:
                self.proc.wait(3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self._out.close()
        if not self._failed:
            shutil.rmtree(self.run_dir, ignore_errors=True)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
