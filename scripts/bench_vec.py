"""Throughput of the vector env as a trainer sees it: n games, resized observations, random actions."""
import sys
import time

from ccrl import make_vec

if __name__ == "__main__":
    n, steps = int(sys.argv[1]), int(sys.argv[2])
    envs = make_vec(n, players=2, obs_size=(160, 100))
    t = time.time()
    obs, info = envs.reset()
    print(f"reset {time.time() - t:.1f}s, obs {obs.shape} {obs.dtype}", flush=True)
    t = time.time()
    done = 0
    for _ in range(steps):
        obs, reward, terminated, truncated, info = envs.step(envs.action_space.sample())
        done += int(terminated.sum() + truncated.sum())
    dt = time.time() - t
    print(f"{n * steps / dt:.0f} env steps/s = {n * steps * 4 / dt / 60:.0f}x realtime, {done} episodes ended")
    print("health", info["health"])
    envs.close()
