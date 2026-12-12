#!/usr/bin/env python3
"""汉字学习数据构建工具（阶段 4）。

输入：
  - data/strokes/<U+XXXX>.json   hanzi-writer-data 原始笔顺数据（由 --fetch 下载）
  - data/cedict.gz               CC-CEDICT 词典（可选，用于释义/组词）
  - curated.py                   人工整理的例句/提示（见同目录）

输出：
  - main/hanzi/hanzi_strokes.bin  笔顺二进制包（索引 + 变长记录）
  - main/hanzi/hanzi_dict.bin     字典二进制包（索引 + JSON 记录）
  - simulator/assets/hanzi_*.bin  同样的文件（PC 端从 assets 目录直接读）

笔顺数据来源：https://github.com/chanind/hanzi-writer-data
（其数据派生自 Make Me a Hanzi，遵循 ARPHIC PUBLIC LICENSE，见 LICENSE-hanzi-writer-data.txt）
词典来源：CC-CEDICT（CC BY-SA 3.0，见 LICENSE-cc-cedict.txt）
人工整理内容：curated.py 中的例句、易错点、记忆方法（本项目原创）。

用法：
  python build_hanzi_data.py --fetch          # 首次：下载笔顺 JSON 并生成
  python build_hanzi_data.py                  # 之后：只重新生成
"""

import argparse
import gzip
import json
import os
import re
import struct
import subprocess
import sys
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.abspath(os.path.join(HERE, "..", ".."))
DATA = os.path.join(HERE, "data")
STROKE_SRC = os.path.join(DATA, "strokes")
OUT_DIRS = [
    os.path.join(PROJECT, "main", "hanzi"),
    os.path.join(PROJECT, "simulator", "assets"),
]

CDN = "https://cdn.jsdelivr.net/npm/hanzi-writer-data@2.0.1/{}.json"

# 第一版常用字表（100 个，去重后使用）；首字「永」是阶段 4 的样板字
CHARS = (
    "永一二三四五六七八九十"    # 11
    "人口手足目耳头心"          # 8  -> 18
    "日月水火山石田土"          # 8  -> 26
    "上下大小中左右"            # 7  -> 33
    "天地你我他她"              # 6  -> 39
    "爸妈好男女多少"            # 7  -> 46
    "学习写字看书"              # 6  -> 52
    "说话听问读"                # 5  -> 57
    "风雨云雪电"                # 5  -> 62
    "花草树木果"                # 5  -> 67
    "鸟鱼虫马牛羊"              # 6  -> 73
    "车门家国"                  # 4  -> 77
    "白红黑长高"                # 5  -> 82
    "飞走跑来去"                # 5  -> 87
    "早晚春夏秋冬"              # 6  -> 93
    "爱友星光空"                # 5  -> 98
    "北京"                      # 2  -> 100
)

COORD = 1000  # 输出坐标系 0..1000（y 向下）


# ---------------------------------------------------------------- SVG 路径
NUM = re.compile(r"-?\d+(?:\.\d+)?")


def tokenize(path):
    """把 SVG path 拆成 (命令, [数字...]) 序列，支持 M/L/Q/C/Z（含相对指令）。"""
    out = []
    i = 0
    cmd = None
    n = len(path)
    while i < n:
        ch = path[i]
        if ch in "MmLlQqCcZzHhVv":
            cmd = ch
            i += 1
            continue
        if ch in " ,\t\r\n":
            i += 1
            continue
        m = NUM.match(path, i)
        if not m:
            i += 1
            continue
        out.append((cmd, float(m.group(0))))
        i = m.end()
    return out


def parse_path(d, closed_tolerance=0.5):
    """解析路径为多段折线（每条子路径一组点）。曲线按固定分段数展平。"""
    tokens = tokenize(d)
    polys = []
    cur = []
    x = y = 0.0
    start = (0.0, 0.0)
    i = 0
    n = len(tokens)

    def push(px, py):
        nonlocal cur
        if cur and abs(cur[-1][0] - px) < 1e-6 and abs(cur[-1][1] - py) < 1e-6:
            return
        cur.append((px, py))

    while i < n:
        cmd, val = tokens[i]
        if cmd is None:
            i += 1
            continue
        rel = cmd.islower()
        c = cmd.upper()
        if c == "Z":
            if cur:
                polys.append(cur)
                cur = []
            x, y = start
            i += 1
            continue
        if c in ("M", "L", "Q", "C"):
            need = {"M": 2, "L": 2, "Q": 4, "C": 6}[c]
            vals = [t[1] for t in tokens[i:i + need]]
            if len(vals) < need:
                break
            i += need
            if c == "M":
                px, py = vals[0], vals[1]
                if rel:
                    px, py = x + px, y + py
                if cur:
                    polys.append(cur)
                cur = []
                x, y = px, py
                start = (x, y)
                push(x, y)
            elif c == "L":
                px, py = vals[0], vals[1]
                if rel:
                    px, py = x + px, y + py
                x, y = px, py
                push(x, y)
            elif c == "Q":
                x1, y1, x2, y2 = vals
                if rel:
                    x1, y1, x2, y2 = x + x1, y + y1, x + x2, y + y2
                steps = 6
                for s in range(1, steps + 1):
                    t = s / steps
                    mt = 1 - t
                    px = mt * mt * x + 2 * mt * t * x1 + t * t * x2
                    py = mt * mt * y + 2 * mt * t * y1 + t * t * y2
                    push(px, py)
                x, y = x2, y2
            else:  # C
                x1, y1, x2, y2, x3, y3 = vals
                if rel:
                    x1, y1 = x + x1, y + y1
                    x2, y2 = x + x2, y + y2
                    x3, y3 = x + x3, y + y3
                steps = 8
                for s in range(1, steps + 1):
                    t = s / steps
                    mt = 1 - t
                    px = (mt ** 3) * x + 3 * (mt ** 2) * t * x1 + 3 * mt * (t ** 2) * x2 + (t ** 3) * x3
                    py = (mt ** 3) * y + 3 * (mt ** 2) * t * y1 + 3 * mt * (t ** 2) * y2 + (t ** 3) * y3
                    push(px, py)
                x, y = x3, y3
        elif c in ("H", "V"):
            v = tokens[i][1]
            i += 1
            if c == "H":
                x = x + v if rel else v
            else:
                y = y + v if rel else v
            push(x, y)
        else:
            i += 1

    if cur:
        polys.append(cur)
    return polys


# ---------------------------------------------------------------- 数据抓取
def fetch_all(chars):
    os.makedirs(STROKE_SRC, exist_ok=True)
    missing = []
    for idx, ch in enumerate(chars):
        dst = os.path.join(STROKE_SRC, "U+%04X.json" % ord(ch))
        if os.path.exists(dst) and os.path.getsize(dst) > 100:
            continue
        url = CDN.format(urllib.parse.quote(ch))
        tmp = dst + ".tmp"
        rc = subprocess.call(["curl", "-s", "-L", "--max-time", "30", "-o", tmp, url])
        ok = rc == 0 and os.path.exists(tmp) and os.path.getsize(tmp) > 100
        if ok:
            os.replace(tmp, dst)
        else:
            if os.path.exists(tmp):
                os.remove(tmp)
            missing.append(ch)
        if (idx + 1) % 10 == 0:
            print("  fetched %d/%d" % (idx + 1, len(chars)))
    if missing:
        print("!! 下载失败：%s" % "".join(missing))
    return missing


# ---------------------------------------------------------------- 笔顺编码
def encode_char(ch):
    src = os.path.join(STROKE_SRC, "U+%04X.json" % ord(ch))
    if not os.path.exists(src):
        return None
    with open(src, "r", encoding="utf-8") as f:
        raw = json.load(f)
    strokes = raw.get("strokes") or []
    medians = raw.get("medians") or []
    if not strokes or len(strokes) != len(medians):
        return None

    outlines = []
    meds = []
    for path, med in zip(strokes, medians):
        polys = parse_path(path)
        # 取点数最多的一条子路径作为笔画轮廓
        if not polys:
            return None
        poly = max(polys, key=len)
        outlines.append([(px, 900.0 - py) for px, py in poly])  # y 轴翻转（hanzi-writer 约定）
        meds.append([(px, 900.0 - py) for px, py in med])

    # 全体点统一缩放居中到 0..COORD
    xs = [p[0] for poly in outlines for p in poly] + [p[0] for m in meds for p in m]
    ys = [p[1] for poly in outlines for p in poly] + [p[1] for m in meds for p in m]
    minx, maxx = min(xs), max(xs)
    miny, maxy = min(ys), max(ys)
    w = max(maxx - minx, 1e-6)
    h = max(maxy - miny, 1e-6)
    scale = (COORD * 0.96) / max(w, h)
    offx = (COORD - w * scale) / 2.0
    offy = (COORD - h * scale) / 2.0

    def tr(pts):
        return [(int(round((px - minx) * scale + offx)), int(round((py - miny) * scale + offy)))
                for px, py in pts]

    outlines = [tr(p) for p in outlines]
    meds = [tr(m) for m in meds]

    blob = bytearray()
    blob += struct.pack("<H", len(outlines))
    for outline, med in zip(outlines, meds):
        blob += struct.pack("<HH", len(med), len(outline))
        for px, py in med:
            blob += struct.pack("<HH", px, py)
        for px, py in outline:
            blob += struct.pack("<HH", px, py)
    return bytes(blob), len(outlines)


def build_strokes(chars):
    blobs = []
    for ch in chars:
        enc = encode_char(ch)
        if enc is None:
            print("  跳过（无笔顺数据）：%s" % ch)
            continue
        blobs.append((ord(ch), enc[0], enc[1]))
    header = b"HZS1" + struct.pack("<HH", 1, len(blobs))
    index_size = 16 * len(blobs)
    offset = len(header) + index_size
    index = bytearray()
    body = bytearray()
    for cp, blob, count in blobs:
        index += struct.pack("<IIIHH", cp, offset + len(body), len(blob), count, 0)
        body += blob
    return header + bytes(index) + bytes(body), len(blobs)


# ---------------------------------------------------------------- 词典
SINGLE_DEF = re.compile(r"^([^\s\[]+)\s+([^\s\[]+)\s+\[([^\]]+)\]\s+/(.+)/$")


CEDICT_URL = "https://www.mdbg.net/chinese/export/cedict/cedict_1_0_ts_utf-8_mdbg.txt.gz"


def ensure_cedict():
    """词典体积较大（约 4MB），不进仓库；缺失时自动下载一次。"""
    path = os.path.join(DATA, "cedict.gz")
    if os.path.exists(path) and os.path.getsize(path) > 1000000:
        return path
    print("下载 CC-CEDICT ...")
    os.makedirs(DATA, exist_ok=True)
    rc = subprocess.call(["curl", "-s", "-L", "--retry", "3", "--max-time", "180", "-o", path,
                          CEDICT_URL])
    if rc != 0 or not os.path.exists(path):
        print("!! 下载失败，跳过词典解析")
        return None
    return path


def load_cedict():
    path = ensure_cedict()
    entries = []
    if path is None:
        return entries
    with gzip.open(path, "rt", encoding="utf-8", errors="ignore") as f:
        for line in f:
            if line.startswith("#"):
                continue
            m = SINGLE_DEF.match(line.strip())
            if not m:
                continue
            trad, simp, pinyin, defs = m.groups()
            entries.append((simp, trad, pinyin, defs.split("/")))
    print("  CC-CEDICT 条目 %d" % len(entries))
    return entries


def pinyin_display(py):
    """CC-CEDICT 的 u: 转 ü，数字声调保留（tone marks 由 UI 字体渲染）。"""
    return py.replace("u:", "ü").replace("v", "ü")


def build_dict(chars, entries):
    import curated

    single = {}
    words_by_first = {}
    for simp, trad, pinyin, defs in entries:
        if len(simp) == 1 and simp not in single:
            single[simp] = (pinyin_display(pinyin), defs)
        elif len(simp) == 2 and simp[0] in chars:
            words_by_first.setdefault(simp[0], []).append((simp, pinyin_display(pinyin), defs))

    records = []
    for ch in chars:
        base = single.get(ch)
        cur = curated.CURATED.get(ch, {})
        if base is None and not cur:
            continue
        pinyin, defs = base if base else (cur.get("pinyin", ""), [])
        # CC-CEDICT 释义形如 ["forever", "perpetual"]，取前 4 条；人工条目优先
        definitions = cur.get("definitions") or [d for d in defs if d][:4]
        words = []
        for w, note in cur.get("words", []):
            pw = next((p for s, p, _ in words_by_first.get(ch, []) if s == w), "")
            words.append({"word": w, "pinyin": pw, "note": note})
        if not words:
            for s, pw, d in words_by_first.get(ch, [])[:4]:
                words.append({"word": s, "pinyin": pw, "note": (d[0] if d else "")})
        rec = {
            "character": ch,
            "pinyin": cur.get("pinyin", pinyin),
            "tone": cur.get("tone", ""),
            "radical": cur.get("radical", ""),
            "stroke_count": cur.get("stroke_count", 0),
            "structure": cur.get("structure", ""),
            "definitions": definitions,
            "words": words,
            "sentences": cur.get("sentences", []),
            "tips": cur.get("tips", []),
            "idioms": cur.get("idioms", []),
            "similar": cur.get("similar", []),
            "source": cur.get("source", "CC-CEDICT"),
        }
        records.append((ord(ch), json.dumps(rec, ensure_ascii=False).encode("utf-8")))

    header = b"HZD1" + struct.pack("<HH", 1, len(records))
    index_size = 12 * len(records)
    offset = len(header) + index_size
    index = bytearray()
    body = bytearray()
    for cp, blob in records:
        index += struct.pack("<III", cp, offset + len(body), len(blob))
        body += blob
    return header + bytes(index) + bytes(body), len(records)


# ---------------------------------------------------------------- 主流程
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fetch", action="store_true", help="下载缺失的笔顺 JSON")
    args = ap.parse_args()

    chars = list(dict.fromkeys(CHARS))
    print("目标汉字 %d 个" % len(chars))
    if args.fetch:
        fetch_all(chars)

    strokes, n_strokes = build_strokes(chars)
    entries = load_cedict()
    dicts, n_dict = build_dict(chars, entries)

    for d in OUT_DIRS:
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "hanzi_strokes.bin"), "wb") as f:
            f.write(strokes)
        with open(os.path.join(d, "hanzi_dict.bin"), "wb") as f:
            f.write(dicts)

    sizes = "笔顺 %d 字 / %.1f KB，字典 %d 字 / %.1f KB" % (
        n_strokes, len(strokes) / 1024.0, n_dict, len(dicts) / 1024.0)
    print("生成完成：" + sizes)
    print("  1000 字估算：笔顺 %.0f KB，字典 %.0f KB" % (
        len(strokes) / 1024.0 / max(n_strokes, 1) * 1000,
        len(dicts) / 1024.0 / max(n_dict, 1) * 1000))


if __name__ == "__main__":
    sys.exit(main())
