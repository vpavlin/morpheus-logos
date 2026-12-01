#!/usr/bin/env python3
"""fake-llm.py — an OpenAI-compatible chat endpoint that streams at a fixed, GPU-like rate, so RLN measurements
reflect the bridge, not the machine. Chunks look like Ollama's (one token per SSE event).
  PORT (11500)  TOK_PER_S (40)  TOKENS (400 per answer)"""
import json, os, random, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
PORT = int(os.environ.get("PORT", 11500)); RATE = float(os.environ.get("TOK_PER_S", 40)); N = int(os.environ.get("TOKENS", 400))
WORDS = ("the river delta forms where sediment carried by a river settles as the flow slows entering "
         "a sea or lake and over centuries builds land that splits the channel into many branches").split()
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        b = json.dumps({"object": "list", "data": [{"id": "fake-40tps", "object": "model"}]}).encode()
        self.send_response(200); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        n = int(req.get("max_tokens") or N); cid = "chatcmpl-%d" % random.randint(1, 10**9); t0 = time.time()
        if not req.get("stream"):
            time.sleep(n / RATE)
            text = " ".join(random.choice(WORDS) for _ in range(n))
            b = json.dumps({"id": cid, "object": "chat.completion", "created": int(t0), "model": "fake-40tps",
                            "choices": [{"index": 0, "message": {"role": "assistant", "content": text}, "finish_reason": "stop"}],
                            "usage": {"prompt_tokens": 10, "completion_tokens": n, "total_tokens": n + 10}}).encode()
            self.send_response(200); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b); return
        self.send_response(200); self.send_header("Content-Type", "text/event-stream"); self.send_header("Cache-Control", "no-cache"); self.send_header("Connection", "close"); self.end_headers()
        for i in range(n):
            ev = {"id": cid, "object": "chat.completion.chunk", "created": int(t0), "model": "fake-40tps", "system_fingerprint": "fp_fake",
                  "choices": [{"index": 0, "delta": {"role": "assistant", "content": " " + random.choice(WORDS)}, "finish_reason": None}]}
            self.wfile.write(("data: " + json.dumps(ev) + "\n\n").encode()); self.wfile.flush()
            time.sleep(max(0, t0 + (i + 1) / RATE - time.time()))
        end = {"id": cid, "object": "chat.completion.chunk", "created": int(t0), "model": "fake-40tps", "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
               "usage": {"prompt_tokens": 10, "completion_tokens": n, "total_tokens": n + 10}}
        self.wfile.write(("data: " + json.dumps(end) + "\n\ndata: [DONE]\n\n").encode()); self.wfile.flush()
ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
