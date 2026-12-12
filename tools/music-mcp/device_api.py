"""设备直连音乐 API（阶段 5 新增，只用 Python 标准库）。

用途：小智固件 / PC 模拟器的「在线音乐」页与语音工具（self.music.*）直接向本机
拉歌，不需要经过 MCP 桥接；设备自己 GET 音频直链、边下边解码播放。

    GET /api/health                        -> {"ok": true, "sources": [...]}
    GET /api/search?q=青花瓷&limit=8       -> {"ok": true, "tracks": [...]}
    GET /api/play_url?source=kuwo&id=...   -> {"ok": true, "url": "...mp3"}

为什么单独写一份而不复用 music_mcp.sources：
    music_mcp 走 httpx + asyncio，是给小智云端 MCP 用的；设备侧只需要三个只读
    接口，用标准库实现可以让「局域网点亮音乐」零依赖（不用装 httpx 也能跑）。
    音源接口逻辑与 music_mcp/sources/*.py 保持一致（酷我 r.s + anti.s、网易云外链）。

运行：
    py -3 tools/music-mcp/device_api.py            # 监听 0.0.0.0:8123
    py -3 device_api.py --port 9000 --selfcheck 青花瓷

免责声明同 README：仅用于学习研究，音乐版权归原权利方所有。
"""

from __future__ import annotations

import argparse
import ast
import json
import logging
import re
import secrets
import socket
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from collections import OrderedDict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Dict, List, Optional, Tuple

USER_AGENT = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/126.0 Safari/537.36"
)
DEFAULT_PORT = 8123
TIMEOUT = 12

logger = logging.getLogger("device_api")


# --------------------------------------------------------------------------- #
# HTTP 工具
# --------------------------------------------------------------------------- #
class _NoRedirect(urllib.request.HTTPRedirectHandler):
    """不让 urllib 自动跟随 302：网易云外链的跳转要做成"直链"返回给设备。"""

    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: D401
        return None


_no_proxy = urllib.request.ProxyHandler({})
_opener_redirect = urllib.request.build_opener(_no_proxy)
_opener_no_redirect = urllib.request.build_opener(_no_proxy, _NoRedirect)


def _get(url: str, headers: Optional[Dict[str, str]] = None,
         follow_redirect: bool = True) -> Tuple[int, Dict[str, str], bytes]:
    request = urllib.request.Request(url, headers=headers or {"User-Agent": USER_AGENT})
    opener = _opener_redirect if follow_redirect else _opener_no_redirect
    try:
        with opener.open(request, timeout=TIMEOUT) as response:
            return response.status, dict(response.headers), response.read()
    except urllib.error.HTTPError as exc:
        return exc.code, dict(exc.headers or {}), exc.read() or b""


def _clean(text: Any) -> str:
    value = str(text or "")
    value = value.replace("\\u0026", "&").replace("\\&", "&").replace("&nbsp;", " ")
    return re.sub(r"\s+", " ", value).strip()


def _parse_loose(text: str) -> Any:
    """酷我返回的是 Python 字面量（单引号 dict），也可能是 JSON。"""
    try:
        return json.loads(text)
    except Exception:
        pass
    try:
        return ast.literal_eval(text)
    except Exception:
        pass
    patched = re.sub(r"\btrue\b", "True", text)
    patched = re.sub(r"\bfalse\b", "False", patched)
    patched = re.sub(r"\bnull\b", "None", patched)
    return ast.literal_eval(patched)


# --------------------------------------------------------------------------- #
# 音源适配（与 music_mcp/sources 同源逻辑）
# --------------------------------------------------------------------------- #
def kuwo_search(query: str, limit: int) -> List[Dict[str, Any]]:
    params = {
        "all": query,
        "ft": "music",
        "itemset": "web_2013",
        "client": "kt",
        "pn": "0",
        "rn": str(limit),
        "rformat": "json",
        "encoding": "utf8",
    }
    url = "https://search.kuwo.cn/r.s?" + urllib.parse.urlencode(params)
    status, _, body = _get(url, {"User-Agent": USER_AGENT, "Referer": "https://www.kuwo.cn/"})
    if status != 200 or not body:
        raise RuntimeError(f"酷我搜索 HTTP {status}")
    data = _parse_loose(body.decode("utf-8", errors="replace"))
    songs: List[Dict[str, Any]] = []
    for item in (data or {}).get("abslist") or []:
        song_id = str(item.get("MUSICRID") or item.get("musicrid") or "")
        title = _clean(item.get("NAME") or item.get("SONGNAME") or "")
        if not song_id or not title:
            continue
        try:
            duration = int(item.get("DURATION") or 0)
        except (TypeError, ValueError):
            duration = 0
        songs.append(
            {
                "id": song_id,
                "source": "kuwo",
                "title": title,
                "artist": _clean(item.get("ARTIST") or "未知歌手"),
                "album": _clean(item.get("ALBUM") or ""),
                "duration_s": duration,
            }
        )
    return songs[:limit]


def kuwo_play_url(song_id: str) -> str:
    for fmt in ("mp3", "aac"):
        params = {"type": "convert_url3", "rid": song_id, "format": fmt, "response": "url"}
        url = "https://antiserver.kuwo.cn/anti.s?" + urllib.parse.urlencode(params)
        status, _, body = _get(url, {"User-Agent": USER_AGENT, "Referer": "https://www.kuwo.cn/"})
        if status != 200 or not body:
            continue
        text = body.decode("utf-8", errors="replace").strip()
        if text.startswith("{"):
            try:
                text = str(json.loads(text).get("url") or "").strip()
            except Exception:
                text = ""
        if text and text.lower() not in ("null", "none", "error"):
            return text
    raise RuntimeError("酷我未返回播放地址（可能是付费/下架歌曲）")


def netease_search(query: str, limit: int) -> List[Dict[str, Any]]:
    params = {"csrf_token": "", "s": query, "type": "1", "offset": "0", "limit": str(limit)}
    url = "https://music.163.com/api/search/get/web?" + urllib.parse.urlencode(params)
    status, _, body = _get(
        url,
        {
            "User-Agent": USER_AGENT,
            "Referer": "https://music.163.com/",
            "Accept": "application/json, text/plain, */*",
        },
    )
    if status != 200 or not body:
        raise RuntimeError(f"网易云搜索 HTTP {status}")
    data = json.loads(body.decode("utf-8", errors="replace"))
    songs_data = ((data.get("result") or {}).get("songs")) or []
    songs: List[Dict[str, Any]] = []
    for item in songs_data:
        song_id = str(item.get("id") or "")
        title = _clean(item.get("name") or "")
        if not song_id or not title:
            continue
        artists = item.get("artists") or item.get("ar") or []
        artist = " / ".join(_clean(a.get("name")) for a in artists if a.get("name")) or "未知歌手"
        album = ""
        album_info = item.get("album") or {}
        if isinstance(album_info, dict):
            album = _clean(album_info.get("name") or "")
        try:
            duration = int(item.get("duration") or 0) // 1000
        except (TypeError, ValueError):
            duration = 0
        songs.append(
            {
                "id": song_id,
                "source": "netease",
                "title": title,
                "artist": artist,
                "album": album,
                "duration_s": duration,
            }
        )
    return songs[:limit]


def netease_play_url(song_id: str) -> str:
    outer = f"https://music.163.com/song/media/outer/url?id={song_id}.mp3"
    status, headers, _ = _get(
        outer,
        {"User-Agent": USER_AGENT, "Referer": "https://music.163.com/"},
        follow_redirect=False,
    )
    if status in (301, 302, 303, 307, 308):
        location = headers.get("Location") or headers.get("location")
        if location:
            return location
    if status == 200:
        return outer
    raise RuntimeError("网易云该歌曲不可用（可能为 VIP/下架）")


SOURCES = {
    "kuwo": {"search": kuwo_search, "url": kuwo_play_url},
    "netease": {"search": netease_search, "url": netease_play_url},
}
SOURCE_ORDER = ["kuwo", "netease"]


_BAD_WORDS = ("dj", "伴奏", "翻唱", "remix", "cover", "铃声", "片段", "live", "女声版", "男声版")


def _score(song: Dict[str, Any], query: str, artist: str = "") -> int:
    """粗略排序：歌手优先，原曲优先，DJ/伴奏/翻唱/片段靠后。"""
    title = str(song.get("title") or "")
    song_artist = str(song.get("artist") or "")
    lowered = title.lower()
    score = 0
    if title == query:
        score += 100
    elif title.startswith(query):
        score += 60
    elif query in title:
        score += 30
    if artist:
        if song_artist == artist:
            score += 90
        elif artist in song_artist or song_artist in artist:
            score += 50
    score -= sum(40 for word in _BAD_WORDS if word in lowered)
    if len(title) <= len(query) + 2:
        score += 10
    duration = int(song.get("duration_s") or 0)
    if duration >= 60:
        score += 5
    elif duration < 30:
        score -= 30
    return score


def search_songs(query: str, limit: int = 8, artist: str = "") -> List[Dict[str, Any]]:
    """按音源顺序搜索，第一个成功的音源返回结果；再按歌手/歌名相关性重排。"""
    keyword = query
    if artist and artist in keyword:
        keyword = keyword.replace(artist, "", 1).strip(" -_")
    last_error = "未知错误"
    for name in SOURCE_ORDER:
        try:
            songs = SOURCES[name]["search"](keyword or query, limit * 2)
        except Exception as exc:  # noqa: BLE001
            last_error = f"{name}: {exc}"
            logger.warning("搜索失败 %s", last_error)
            continue
        if songs:
            songs.sort(key=lambda song: _score(song, keyword or query, artist), reverse=True)
            return songs[:limit]
    raise RuntimeError(f"没有搜索到「{query}」（{last_error}）")


def resolve_play_url(source: str, song_id: str, title: str = "", artist: str = "") -> str:
    """先用原 ID 解析；失效时按歌名/歌手在目标音源重新找 ID，避免跨音源误用 ID。"""
    order = [source] if source in SOURCES else []
    order += [name for name in SOURCE_ORDER if name not in order]
    last_error = "未知错误"
    for name in order:
        try:
            return SOURCES[name]["url"](song_id)
        except Exception as exc:  # noqa: BLE001
            last_error = f"{name}: {exc}"
            logger.warning("解析失败 %s", last_error)
        if not title:
            continue
        try:
            candidates = search_songs(title, 5, artist)
            for candidate in candidates:
                if candidate.get("source") != name:
                    continue
                try:
                    return SOURCES[name]["url"](str(candidate.get("id") or ""))
                except Exception as exc:  # noqa: BLE001
                    last_error = f"{name}候选 {candidate.get('title')}: {exc}"
        except Exception as exc:  # noqa: BLE001
            last_error = f"{name}重新搜索: {exc}"
    raise RuntimeError(f"无法解析播放地址（{last_error}）")


_STREAM_LOCK = threading.Lock()
_STREAM_TOKENS: "OrderedDict[str, str]" = OrderedDict()
_MAX_STREAM_TOKENS = 64


def _register_stream_token(upstream_url: str) -> str:
    token = secrets.token_hex(8)
    with _STREAM_LOCK:
        _STREAM_TOKENS[token] = upstream_url
        while len(_STREAM_TOKENS) > _MAX_STREAM_TOKENS:
            _STREAM_TOKENS.popitem(last=False)
    return token


def _lookup_stream_token(token: str) -> Optional[str]:
    with _STREAM_LOCK:
        return _STREAM_TOKENS.get(token)


# --------------------------------------------------------------------------- #
# HTTP 服务
# --------------------------------------------------------------------------- #
class Handler(BaseHTTPRequestHandler):
    server_version = "xiaozhi-device-music/1.0"
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args: Any) -> None:  # 更安静、更可控
        logger.info("%s - %s", self.address_string(), fmt % args)

    def _json(self, payload: Dict[str, Any], status: int = 200) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def _proxy_stream(self, upstream_url: str) -> None:
        headers = {"User-Agent": USER_AGENT, "Accept": "*/*"}
        if "kuwo.cn" in upstream_url:
            headers["Referer"] = "https://www.kuwo.cn/"
        elif "163.com" in upstream_url or "126.net" in upstream_url:
            headers["Referer"] = "https://music.163.com/"
        req = urllib.request.Request(upstream_url, headers=headers)
        with _opener_redirect.open(req, timeout=20) as resp:
            status = getattr(resp, "status", 200)
            content_type = resp.headers.get("Content-Type") or "audio/mpeg"
            content_length = resp.headers.get("Content-Length")
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            if content_length:
                self.send_header("Content-Length", content_length)
            self.send_header("Connection", "close")
            self.end_headers()
            try:
                while True:
                    chunk = resp.read(8192)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                pass

    def do_GET(self) -> None:  # noqa: N802
        parsed = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(parsed.query)
        try:
            if parsed.path == "/api/health":
                self._json({"ok": True, "sources": SOURCE_ORDER, "service": "device-music"})
                return
            if parsed.path == "/api/search":
                keyword = (query.get("q") or [""])[0].strip()
                if not keyword:
                    self._json({"ok": False, "error": "缺少 q 参数"}, 400)
                    return
                limit = int((query.get("limit") or ["8"])[0])
                artist = (query.get("artist") or [""])[0].strip()
                self._json({"ok": True,
                            "tracks": search_songs(keyword, max(1, min(limit, 20)), artist)})
                return
            if parsed.path == "/api/play_url":
                song_id = (query.get("id") or [""])[0].strip()
                source = (query.get("source") or ["kuwo"])[0].strip()
                title = (query.get("title") or [""])[0].strip()
                artist = (query.get("artist") or [""])[0].strip()
                if not song_id and not title:
                    self._json({"ok": False, "error": "缺少 id 或 title 参数"}, 400)
                    return
                upstream = resolve_play_url(source, song_id, title, artist)
                host = self.headers.get("Host") or f"127.0.0.1:{self.server.server_port}"
                token = _register_stream_token(upstream)
                proxy_url = f"http://{host}/api/stream?token={token}"
                self._json({"ok": True, "url": proxy_url, "upstream_url": upstream})
                return
            if parsed.path == "/api/stream":
                token = (query.get("token") or [""])[0].strip()
                upstream = _lookup_stream_token(token)
                if not upstream:
                    self._json({"ok": False, "error": "音频流令牌无效或已过期"}, 404)
                    return
                self._proxy_stream(upstream)
                return
            self._json({"ok": False, "error": f"未知接口 {parsed.path}"}, 404)
        except Exception as exc:  # noqa: BLE001
            logger.exception("请求失败: %s", self.path)
            self._json({"ok": False, "error": str(exc)}, 500)


def _lan_hint(port: int) -> List[str]:
    hints = [f"  本机：http://127.0.0.1:{port}"]
    try:
        name = socket.gethostname()
        for info in socket.getaddrinfo(name, None, socket.AF_INET):
            address = info[4][0]
            if not address.startswith("127."):
                hints.append(f"  局域网：http://{address}:{port}   (设备用这个)")
    except Exception:  # noqa: BLE001
        pass
    return hints


def main() -> int:
    parser = argparse.ArgumentParser(description="小智设备直连音乐 API")
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--selfcheck", default="", help="只跑一次搜索/解析，不起服务")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(levelname)s %(message)s",
    )

    if args.selfcheck:
        keyword = args.selfcheck
        try:
            songs = search_songs(keyword, 3)
            for index, song in enumerate(songs, 1):
                print(f"{index}. {song['title']} - {song['artist']} ({song['source']})")
            if songs:
                url = resolve_play_url(songs[0]["source"], songs[0]["id"])
                print("播放地址:", url[:120] + ("..." if len(url) > 120 else ""))
            return 0
        except Exception as exc:  # noqa: BLE001
            print("自检失败:", exc, file=sys.stderr)
            return 1

    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print("设备直连音乐 API 已启动：")
    for line in _lan_hint(args.port):
        print(line)
    print("接口：/api/health  /api/search?q=  /api/play_url?source=&id=")
    print("Ctrl+C 退出")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n已停止")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
