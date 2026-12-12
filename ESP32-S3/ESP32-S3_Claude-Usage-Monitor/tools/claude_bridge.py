#!/usr/bin/env python3
"""Claude usage bridge for the ESP32 monitor (standard library only).

Runs on the PC where Claude Code is logged in and serves one JSON document over HTTP:

    GET http://<pc>:8787/usage
    {
      "plan": "MAX",
      "five_hour": {"utilization": 35.0, "resets_at": "2026-10-17T17:45:00Z"},
      "seven_day": {"utilization": 14.0, "resets_at": "2026-10-20T09:00:00Z"},
      "today":     {"tokens": 1240000, "messages": 218},
      "hours":     [0, 0, ..., 53210, 0],          # tokens per local hour of today (24 values)
      "usage_error": null,                          # set when the limits could not be fetched
      "generated_at": "2026-10-17T15:30:00Z"
    }

 * Limits (%): the same undocumented endpoint `/usage` in Claude Code uses,
   GET https://api.anthropic.com/api/oauth/usage with the Claude Code OAuth token. The bridge only
   READS the token (never refreshes it, so it cannot log Claude Code out). The token lives a few
   hours; Claude Code renews it while you use it. A 401 just means "open Claude Code once".
 * Tokens (today / per hour): summed from ~/.claude/projects/**/*.jsonl, de-duplicated by
   message id + request id. Covers this machine only.

Usage:  python tools/claude_bridge.py            # serve on 0.0.0.0:8787
        python tools/claude_bridge.py --once     # print the JSON once and exit (test)
"""
import argparse
import json
import os
import platform
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

CLAUDE_DIR = Path(os.environ.get("CLAUDE_CONFIG_DIR", str(Path.home() / ".claude")))
USAGE_URL = "https://api.anthropic.com/api/oauth/usage"
USAGE_TTL_OK = 120      # seconds between calls to Anthropic (it answers 429 if polled too often)
USAGE_TTL_ERR = 60
LOGS_TTL = 15

_lock = threading.Lock()
_usage_cache = {"at": 0.0, "data": None, "error": None}
_logs_cache = {"at": 0.0, "data": None}
_file_cache = {}        # path -> (mtime_ns, size, [(key, date, hour, tokens), ...])


# ---------------------------------------------------------------- limits (%)

def read_credentials():
    """Returns the claudeAiOauth dict from the credentials file / macOS Keychain, or {}."""
    path = CLAUDE_DIR / ".credentials.json"
    raw = None
    if path.exists():
        raw = path.read_text(encoding="utf-8")
    elif platform.system() == "Darwin":
        try:
            raw = subprocess.run(
                ["security", "find-generic-password", "-s", "Claude Code-credentials", "-w"],
                capture_output=True, text=True, check=True).stdout
        except (OSError, subprocess.CalledProcessError):
            raw = None
    if not raw:
        return {}
    try:
        data = json.loads(raw)
    except ValueError:
        return {}
    return data.get("claudeAiOauth") or data


def fetch_limits():
    cred = read_credentials()
    token = cred.get("accessToken")
    if not token:
        return None, "no token (log in with `claude` first)", cred
    req = urllib.request.Request(USAGE_URL, headers={
        "Authorization": "Bearer " + token,
        "anthropic-beta": "oauth-2025-04-20",
        "Accept": "application/json",
        "User-Agent": "claude-usage-bridge/1.0",
    })
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            return json.load(r), None, cred
    except urllib.error.HTTPError as e:
        hint = " - open Claude Code once to renew the token" if e.code == 401 else ""
        return None, "HTTP %d%s" % (e.code, hint), cred
    except (urllib.error.URLError, OSError, ValueError) as e:
        return None, str(e), cred


def limits():
    now = time.time()
    c = _usage_cache
    ttl = USAGE_TTL_OK if c["error"] is None else USAGE_TTL_ERR
    if c["data"] is None and c["error"] is None or now - c["at"] >= ttl:
        data, err, cred = fetch_limits()
        c["at"] = now
        c["error"] = err
        c["plan"] = str(cred.get("subscriptionType") or "").upper()
        if data is not None:        # keep the last good numbers when a refresh fails
            c["data"] = data
    return c


# ---------------------------------------------------------------- tokens (logs)

def parse_file(path):
    rows = []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if '"usage"' not in line:
                continue
            try:
                e = json.loads(line)
            except ValueError:
                continue
            msg = e.get("message") or {}
            u = msg.get("usage")
            ts = e.get("timestamp")
            if not isinstance(u, dict) or not ts:
                continue
            try:
                t = datetime.fromisoformat(ts.replace("Z", "+00:00")).astimezone()
            except ValueError:
                continue
            tokens = sum(int(u.get(k) or 0) for k in (
                "input_tokens", "output_tokens",
                "cache_creation_input_tokens", "cache_read_input_tokens"))
            mid, rid = msg.get("id"), e.get("requestId")
            key = (mid, rid) if mid and rid else (path, len(rows))
            rows.append((key, t.date().isoformat(), t.hour, tokens))
    return rows


def token_stats():
    now = time.time()
    if _logs_cache["data"] is not None and now - _logs_cache["at"] < LOGS_TTL:
        return _logs_cache["data"]

    today = datetime.now().astimezone().date().isoformat()
    midnight = datetime.now().astimezone().replace(hour=0, minute=0, second=0, microsecond=0).timestamp()
    seen = set()
    hours = [0] * 24
    messages = 0
    for p in (CLAUDE_DIR / "projects").rglob("*.jsonl"):
        try:
            st = p.stat()
        except OSError:
            continue
        if st.st_mtime < midnight:      # untouched today: cannot contain today's messages
            continue
        cached = _file_cache.get(p)
        if cached is None or cached[0] != st.st_mtime_ns or cached[1] != st.st_size:
            try:
                cached = (st.st_mtime_ns, st.st_size, parse_file(p))
            except OSError:
                continue
            _file_cache[p] = cached
        for key, date, hour, tokens in cached[2]:
            if date != today or key in seen:
                continue
            seen.add(key)
            hours[hour] += tokens
            messages += 1
    data = {"tokens": sum(hours), "messages": messages, "hours": hours}
    _logs_cache.update(at=now, data=data)
    return data


# ---------------------------------------------------------------- document

def build():
    with _lock:
        lim = limits()
        tok = token_stats()
    doc = {"plan": lim.get("plan") or ""}
    if lim["data"] is not None:     # absent keys = limits unknown; null = no active window
        doc["five_hour"] = lim["data"].get("five_hour")
        doc["seven_day"] = lim["data"].get("seven_day")
    doc.update({
        "today": {"tokens": tok["tokens"], "messages": tok["messages"]},
        "hours": tok["hours"],
        "usage_error": lim["error"],
        "generated_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    })
    return doc


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.split("?")[0] not in ("/", "/usage"):
            self.send_error(404)
            return
        body = json.dumps(build()).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.address_string(), fmt % args))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8787)
    ap.add_argument("--once", action="store_true", help="print the JSON once and exit")
    args = ap.parse_args()

    if args.once:
        print(json.dumps(build(), indent=2))
        return
    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    print("Claude usage bridge on http://%s:%d/usage  (Ctrl+C to stop)" % (args.host, args.port))
    print("Reading", CLAUDE_DIR)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
