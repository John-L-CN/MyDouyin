#!/usr/bin/env python3
"""mock CMS (TVBox type 1) site for the Switch client's integration test.

Serves the JSON API the core's tvbox adapter queries, a cover, and an HLS
stream from test/media (make it with test/make-media.sh). Nothing here talks to
a real platform: the point is to drive the real Go core and the real C client
over one local HTTP server.
"""
import argparse
import json
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

ROOT = os.path.dirname(os.path.abspath(__file__))
MEDIA = os.path.join(ROOT, "media")

MOVIES = [
    {
        "vod_id": 1,
        "vod_name": "本地测试影片",
        "vod_pic": "/pic.jpg",
        "vod_remarks": "更新至 2 集",
        "type_name": "测试",
        "vod_year": "2026",
        "vod_area": "局域网",
        "vod_actor": "测试演员",
        "vod_director": "测试导演",
        "vod_content": "这个条目由 mock CMS 提供，用来验证 Switch 客户端从核心拿数据、再通过核心的媒体代理播放本地 HLS。",
        "vod_play_from": "线路一",
        "vod_play_url": "第1集$/v/1.m3u8#第2集$/v/2.m3u8",
    },
    {
        "vod_id": 2,
        "vod_name": "第二部测试影片（竖屏）",
        "vod_pic": "/pic.jpg",
        "vod_remarks": "全 1 集",
        "type_name": "测试",
        "vod_year": "2026",
        "vod_play_from": "线路一",
        "vod_play_url": "正片$/v/1.m3u8",
    },
]


class Handler(BaseHTTPRequestHandler):
    server_version = "mock-cms/1.0"

    def log_message(self, fmt, *args):
        sys.stderr.write("mock-cms: " + fmt % args + "\n")

    def _json(self, obj, status=200):
        body = json.dumps(obj, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _file(self, path, ctype):
        try:
            with open(path, "rb") as f:
                data = f.read()
        except OSError:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Accept-Ranges", "bytes")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        base = "http://%s" % self.headers.get("Host", "127.0.0.1")
        if u.path.endswith("/api.php/provide/vod/") or u.path == "/api.php":
            ac = (q.get("ac") or [""])[0]
            wd = (q.get("wd") or [""])[0]
            t = (q.get("t") or [""])[0]
            items = MOVIES
            if wd:
                items = [m for m in MOVIES if wd in m["vod_name"]]
            if t and t not in ("", "0", "1"):
                items = [m for m in MOVIES if m["type_name"] == t]
            out = []
            for m in items:
                m = dict(m)
                m["vod_pic"] = base + m["vod_pic"]
                play = m["vod_play_url"]
                parts = []
                for seg in play.split("#"):
                    title, _, path = seg.partition("$")
                    parts.append(title + "$" + base + path)
                m["vod_play_url"] = "#".join(parts)
                out.append(m)
            self._json({
                "class": [{"type_id": "1", "type_name": "测试"}],
                "filters": {},
                "list": out,
                "page": int((q.get("pg") or ["1"])[0] or 1),
                "pagecount": 1,
                "total": len(out),
                "limit": 20,
                "msg": "ok",
                "ac": ac,
            })
            return
        if u.path == "/tv":
            # A navigation page like 饭太硬.cc/tv: the config is a copy button.
            base = "http://" + self.headers.get("Host", "127.0.0.1")
            page = (
                "<!doctype html><html><head><title>mock nav</title></head><body>"
                "<button data-clipboard-text=\"" + base + "/sub.json\">复制配置</button>"
                "<a href=\"" + base + "/pic.jpg\">logo</a>"
                "<button data-clipboard-text=\"" + base + "/missing.json\">坏链接</button>"
                "</body></html>"
            ).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(page)))
            self.end_headers()
            self.wfile.write(page)
            return
        if u.path == "/sub.json":
            self._file(os.path.join(ROOT, "sub.json"), "application/json; charset=utf-8")
            return
        if u.path == "/pic.jpg":
            self._file(os.path.join(MEDIA, "pic.jpg"), "image/jpeg")
            return
        if u.path.startswith("/v/"):
            name = os.path.basename(u.path)
            ctype = "application/vnd.apple.mpegurl" if name.endswith(".m3u8") else "video/mp2t"
            self._file(os.path.join(MEDIA, name), ctype)
            return
        self.send_error(404)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=18999)
    ap.add_argument("--bind", default="127.0.0.1")
    args = ap.parse_args()
    srv = ThreadingHTTPServer((args.bind, args.port), Handler)
    print("mock-cms: http://%s:%d/api.php/provide/vod/" % (args.bind, args.port), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
