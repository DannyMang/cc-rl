"""Random actions for a while; prints throughput and what the env reported. Optional: output dir for frames."""
import sys
import time
from pathlib import Path

from PIL import Image

from ccrl import CastleCrashersEnv

players = int(sys.argv[1]) if len(sys.argv) > 1 else 1
steps = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
out = Path(sys.argv[3]) if len(sys.argv) > 3 else None

env = CastleCrashersEnv(players=players)
t = time.time()
obs, info = env.reset()
print(f"reset {time.time() - t:.1f}s", obs.shape, info, flush=True)
t = time.time()
low = [1.0] * players
for i in range(steps):
    obs, reward, terminated, truncated, info = env.step(env.action_space.sample())
    low = [min(a, b) for a, b in zip(low, info["health"])]
    if out and i % (steps // 8) == 0:
        out.mkdir(parents=True, exist_ok=True)
        Image.fromarray(obs).save(out / f"{i:06d}.png")
    if terminated:
        print("terminated at step", i, info, flush=True)
        break
dt = time.time() - t
print(f"{i + 1} steps in {dt:.1f}s = {(i + 1) / dt:.0f} steps/s, {(i + 1) * env.frame_skip / dt / 60:.1f}x realtime")
print("lowest health seen", low, "last info", info)
t = time.time()
obs, info = env.reset()
print(f"second reset {time.time() - t:.1f}s", info)
env.close()
