"""N game instances at once, random actions; prints per-instance and total throughput."""
import sys
import time
from multiprocessing import Process, Queue

from ccrl import CastleCrashersEnv


def worker(i, steps, q):
    env = CastleCrashersEnv(players=2)
    t = time.time()
    env.reset()
    boot = time.time() - t
    t = time.time()
    resets = 0
    for _ in range(steps):
        _, _, terminated, truncated, _ = env.step(env.action_space.sample())
        if terminated or truncated:
            env.reset()
            resets += 1
    q.put((i, boot, steps / (time.time() - t), resets))
    env.close()


if __name__ == "__main__":
    n, steps = int(sys.argv[1]), int(sys.argv[2])
    q = Queue()
    procs = [Process(target=worker, args=(i, steps, q)) for i in range(n)]
    [p.start() for p in procs]
    rows = []
    while len(rows) < n and any(p.is_alive() for p in procs):
        try:
            rows.append(q.get(timeout=1))
        except Exception:
            pass
    while not q.empty():
        rows.append(q.get())
    rows.sort()
    [p.join() for p in procs]
    if len(rows) < n:
        print(f"{n - len(rows)} of {n} instances failed")
    for i, boot, sps, resets in rows:
        print(f"instance {i}: boot {boot:.1f}s, {sps:.0f} steps/s, {resets} resets")
    total = sum(r[2] for r in rows)
    print(f"total {total:.0f} steps/s = {total * 4 / 60:.0f}x realtime across {len(rows)} instances")
