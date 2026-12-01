#!/usr/bin/env python3
"""bench.py — RLN cost of Morpheus over Logos Delivery under load (testbed/rln/README.md).
Needs: the local chain + provider #2 registered (rln.json), fake-llm.py, provider #2 node on :3336 and the bench
consumer node (API :8085), and both bridges up (rln/up.sh). For each concurrency N: N workers run back-to-back
streamed chats (each its own Morpheus session) for DURATION seconds; both bridges' counters are diffed.
Prints a table and writes results.json."""
import base64, json, os, subprocess, sys, threading, time, urllib.request
HERE = os.path.dirname(os.path.abspath(__file__))
AUTH = "Basic " + base64.b64encode(b"admin:testbed").decode()
DURATION = int(os.environ.get("DURATION", 300)); LEVELS = [int(x) for x in os.environ.get("LEVELS", "1,2,4,8").split(",")]
TOKENS = int(os.environ.get("TOKENS", 400))
rln = json.load(open(os.path.join(HERE, "rln.json")))

def req(method, path, body=None, headers=None, timeout=300, user=0):
    r = urllib.request.Request(f"http://127.0.0.1:{8090 + user}" + path, method=method, data=json.dumps(body).encode() if body is not None else None,
                               headers={"Authorization": AUTH, "Content-Type": "application/json", **(headers or {})})
    return urllib.request.urlopen(r, timeout=timeout)

def status(sess):
    out = subprocess.run([os.path.join(HERE, "up.sh"), "status-json", sess], capture_output=True, text=True, timeout=120).stdout.strip().splitlines()
    return json.loads(out[-1])["tunnel"]

def open_session(user, tries=5):
    for i in range(tries):
        try:
            with req("POST", f"/blockchain/models/{rln['modelId']}/session", {"sessionDuration": 3600, "failover": False, "directPayment": True}, user=user) as r:
                return (user, json.load(r)["sessionID"])
        except Exception as e:
            print("session open failed, retrying:", e, flush=True); time.sleep(10)
    raise SystemExit("could not open sessions")

def chat(us):
    user, sid = us
    body = {"stream": True, "max_tokens": TOKENS, "messages": [{"role": "user", "content": "Tell me about river deltas."}]}
    n = 0
    with req("POST", "/v1/chat/completions", body, {"session_id": sid}, timeout=600, user=user) as r:
        for line in r:
            if line.startswith(b"data:") and b"[DONE]" not in line: n += 1
    return n

def run_level(n, sessions):
    stop = time.time() + DURATION; done = []; errs = []
    def worker(sid):
        while time.time() < stop:
            try: done.append(chat(sid))
            except Exception as e: errs.append(str(e)); time.sleep(2)
    ts = [threading.Thread(target=worker, args=(s,)) for s in sessions[:n]]
    for t in ts: t.start()
    for t in ts: t.join()
    return done, errs

keys = ["msgsOut", "bytesOut", "retransmits", "dataPlainOut", "dataSealedOut", "dataZlibOut", "msgsIn"]
need = max(LEVELS)
print(f"opening {need} sessions…", flush=True)
sessions = [open_session(u) for u in range(need)]
results = []
for n in LEVELS:
    p0, c0 = status("p"), status("c"); t0 = time.time()
    done, errs = run_level(n, sessions)
    secs = time.time() - t0
    p1, c1 = status("p"), status("c")
    d = {k: p1[k] - p0[k] for k in keys}; dc = {k: c1[k] - c0[k] for k in keys}
    per10 = lambda x: round(x * 600 / secs)
    r = {"streams": n, "seconds": round(secs), "answers": len(done), "chunks": sum(done), "errors": len(errs),
         "provider_msgs_per_10min": per10(d["msgsOut"]), "consumer_msgs_per_10min": per10(dc["msgsOut"]),
         "provider_kib_per_s": round(d["bytesOut"] / secs / 1024, 1), "provider_wire_kib_per_s": round(d["bytesOut"] * 4 / 3 / secs / 1024, 1),
         "plain_kib_per_s": round(d["dataPlainOut"] / secs / 1024, 1),
         "zlib_ratio": round(d["dataPlainOut"] / d["dataZlibOut"], 2) if d["dataZlibOut"] else None,
         "framing_overhead": round(d["bytesOut"] / d["dataPlainOut"], 2) if d["dataPlainOut"] else None,
         "provider_retransmits": d["retransmits"], "consumer_retransmits": dc["retransmits"], "first_error": errs[0][:160] if errs else ""}
    results.append(r); print(json.dumps(r), flush=True)
json.dump(results, open(os.path.join(HERE, "results.json"), "w"), indent=1)
print("\n| streams | answers | provider msgs/10 min | consumer msgs/10 min | provider wire KiB/s | zlib ratio | framing ×| retransmits p/c |")
print("|---|---|---|---|---|---|---|---|")
for r in results:
    print(f"| {r['streams']} | {r['answers']} | {r['provider_msgs_per_10min']} | {r['consumer_msgs_per_10min']} | {r['provider_wire_kib_per_s']} | {r['zlib_ratio']} | {r['framing_overhead']} | {r['provider_retransmits']}/{r['consumer_retransmits']} |")
