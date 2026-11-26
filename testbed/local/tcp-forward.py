#!/usr/bin/env python3
"""tcp-forward.py LISTEN_PORT TARGET_HOST:PORT — the baseline (direct TCP) in place of the Delivery bridges.
Logs bytes per connection so the tunnel's overhead can be compared."""
import asyncio, sys
lp = int(sys.argv[1]); th, tp = sys.argv[2].rsplit(":", 1)
async def pipe(r, w, tally, k):
    try:
        while (b := await r.read(65536)):
            tally[k] += len(b); w.write(b); await w.drain()
    finally:
        w.close()
async def handle(cr, cw):
    sr, sw = await asyncio.open_connection(th, int(tp))
    t = {"up": 0, "down": 0}
    await asyncio.gather(pipe(cr, sw, t, "up"), pipe(sr, cw, t, "down"), return_exceptions=True)
    print(f"conn closed: up={t['up']} down={t['down']}", flush=True)
async def main():
    s = await asyncio.start_server(handle, "127.0.0.1", lp)
    print(f"forwarding 127.0.0.1:{lp} -> {th}:{tp}", flush=True)
    await s.serve_forever()
asyncio.run(main())
