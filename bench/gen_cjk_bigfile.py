# -*- coding: utf-8 -*-
"""生成 LiteText 压力测试用的超大 CJK 文本文件。

用法:
    python bench/gen_cjk_bigfile.py --out <路径> [选项]

选项:
    --target-mb M      文件总大小目标（默认 100，允许 ±2%）
    --min-lines N      最少行数（默认 10,000,000）
    --huge N           超长行条数（默认 5）
    --huge-mb M        每条超长行的目标体积 MB（默认 6.0，即单行 > 5 MB）
    --long N           普通长行条数（默认 20）
    --long-kb-min/max  普通长行体积范围 KB（默认 32–512，随机）
    --eol CRLF|LF      换行风格（默认 CRLF）
    --seed S           随机种子
    --block-bytes B    写入缓冲区大小（默认 8 MiB）

产物特征：纯 CJK（U+4E00–U+9FFF）正文，句内混入中文标点与少量空白；行数 ≥ 1000 万；
含若干条 6 MB 左右的超长单行；总大小约 100 MB。生成后自行调用统计逻辑复核，
不达标则以退出码 1 结束。
"""

import argparse
import io
import os
import random
import sys
import time

CJK_START = 0x4E00
CJK_COUNT = 0x9FFF - 0x4E00 + 1
EOL_BYTES = {"CRLF": 2, "LF": 1}

PUNCT = "，、。；：？！……——“”‘’（）《》"
END_PUNCT = "，。；：、"


def build_pool(rng: random.Random) -> str:
    # 常用字分布：前 3500 个区段字权重高（近似常用字），其余均匀
    chars = [chr(CJK_START + rng.randrange(0, CJK_COUNT)) for _ in range(3500)]
    chars += [chr(CJK_START + rng.randrange(0, CJK_COUNT)) for _ in range(1500)]
    return "".join(chars)


STEP_BYTES = {"　": 3, " ": 1, "，": 3, "。": 3, "\t": 1, "、": 3, "；": 3, "：": 3}


def make_line(pool: str, n_bytes: int, rng: random.Random, sentence_len: int) -> str:
    """生成约 n_bytes 字节的中文句子串（按句加标点、偶尔换气加空格，按真实 UTF-8 字节预算）。"""
    out = []
    left = max(3, n_bytes)
    pool_len = len(pool)
    while left >= 3:
        seg = min(sentence_len + rng.randrange(-3, 4), left // 3)
        if seg <= 0:
            seg = min(left // 3, 4)
        chunk = "".join(pool[rng.randrange(pool_len)] for _ in range(seg))
        left -= seg * 3
        if left >= 3:
            r = rng.random()
            if r < 0.08 and left >= 6:
                chunk += "　"
                left -= 3
            elif r < 0.11 and left >= 4:
                chunk += " "
                left -= 1
            punct = END_PUNCT[rng.randrange(len(END_PUNCT))]
            chunk += punct
            left -= STEP_BYTES[punct]
            if punct == "。" and left >= 4 and rng.random() < 0.5:
                chunk += "\t"
                left -= 1
        out.append(chunk)
    return "".join(out)


def make_short(pool: str, n_bytes: int, rng: random.Random) -> list[str]:
    """生成一条约 n_bytes 字节的短行：汉字 3 字节，标点/空白按真实字节计。"""
    out = []
    left = n_bytes
    pool_len = len(pool)
    while left >= 3:
        seg = min(left // 3, rng.randint(6, 26))
        if seg <= 0:
            break
        out.append("".join(pool[rng.randrange(pool_len)] for _ in range(seg)))
        left -= seg * 3
        if left >= 3:
            tok = "　" if rng.random() < 0.06 else ("，" if rng.random() < 0.7 else "。")
            out.append(tok)
            left -= STEP_BYTES[tok]
    if not out:
        out.append(pool[rng.randrange(pool_len)])
    return ["".join(out)]


def plan(args: argparse.Namespace, rng: random.Random) -> dict:
    """分配预算：长行按精确字节规划；剩余字节均摊给短行。"""
    budget = int(args.target_mb * 1024 * 1024)
    eol = EOL_BYTES[args.eol.upper()]
    long_specs = [("huge", int(args.huge_mb * 1024 * 1024)) for _ in range(args.huge)]
    kb_hi = max(args.long_kb_min, args.long_kb_max)
    for _ in range(args.long):
        kb = rng.randint(args.long_kb_min, kb_hi)
        long_specs.append(("long", kb * 1024))
    long_bytes = sum(b for _, b in long_specs) + len(long_specs) * eol
    short_budget = budget - long_bytes
    need_lines = max(0, args.min_lines - len(long_specs))
    if need_lines:
        avail = short_budget - need_lines * eol
        avg_bytes = avail / need_lines
        if avg_bytes < 3:
            sys.exit(
                "无法同时满足：%d 行、约 %.1f MB，长行另占 %.1f MB，短行每行只剩 %.1f 字节。"
                "请调小 --huge-mb / --long 或降低 --min-lines。"
                % (args.min_lines, args.target_mb, long_bytes / 1048576.0, avg_bytes)
            )
    total_lines = need_lines + len(long_specs)
    positions = sorted(rng.sample(range(1, total_lines + 1), len(long_specs))) if long_specs else []
    return dict(
        long_specs=long_specs,  # [(kind, 目标字节数)]
        positions=positions,  # 长行所在行号（1 起）
        total_lines=total_lines,  # 总行数
        need_lines=need_lines,  # 需要产出的短行数
        short_left=short_budget,  # 短行剩余字节预算
        eol=eol,
    )


def generate(args: argparse.Namespace) -> bool:
    rng = random.Random(args.seed)
    pool = build_pool(rng)
    p = plan(args, rng)
    eol_b = b"\r\n" if args.eol.upper() == "CRLF" else b"\n"
    long_at = dict(zip(p["positions"], p["long_specs"]))

    out = io.BufferedWriter(io.FileIO(args.out, "xb"))
    buf = bytearray()
    eol_b_len = len(eol_b)
    stats = {"lines": 0, "bytes": 0, "max_len": 0, "huge": [], "short_left": p["short_left"]}

    def flush(final=False):
        nonlocal buf
        if buf:
            out.write(buf)
            stats["bytes"] += len(buf)
        buf = bytearray()

    def emit_lines(texts):
        for t in texts:
            b = t.encode("utf-8")
            buf.extend(b)
            buf.extend(eol_b)
            stats["lines"] += 1
            if len(b) > stats["max_len"]:
                stats["max_len"] = len(b)
            if len(b) > 5 * 1024 * 1024:
                stats["huge"].append((stats["lines"], len(b)))

    t0 = time.time()
    try:
        remaining_lines = p["need_lines"]
        for li in range(1, p["total_lines"] + 1):
            if li in long_at:
                kind, target_bytes = long_at[li]
                emit_lines([make_line(pool, target_bytes, rng, 40 if kind == "long" else 120)])
            else:
                # 当前行仍在预算中，后续每行至少保留一个汉字和换行符。
                if remaining_lines == 1:
                    n = max(1, stats["short_left"] - eol_b_len)
                else:
                    avg = (stats["short_left"] - remaining_lines * eol_b_len) / remaining_lines
                    n = int(avg * (0.8 + 0.4 * rng.random()))
                    available = stats['short_left'] - (remaining_lines - 1) * (3 + eol_b_len) - eol_b_len
                    n = max(3, min(n, available))
                texts = make_short(pool, n, rng)
                stats["short_left"] -= sum(len(t.encode("utf-8")) for t in texts) + len(texts) * eol_b_len
                emit_lines(texts)
                remaining_lines -= 1
            if len(buf) >= args.block_bytes:
                flush()
                if stats["lines"] % 1000000 < 100:
                    sys.stderr.write(
                        "  %d / %d 行, %.1f MB, %.1fs\n"
                        % (stats["lines"], p["total_lines"], stats["bytes"] / 1048576.0, time.time() - t0)
                    )
                    sys.stderr.flush()
        flush()
    finally:
        out.close()

    size = os.path.getsize(args.out)
    ok = True
    print("📄 已生成 %s" % args.out)
    print("  目标大小    : %.1f MB  实际 %.2f MB" % (args.target_mb, size / 1048576.0))
    print("  行数        : %d (目标 ≥ %d)" % (stats["lines"], args.min_lines))
    print("  最长行      : %.2f MB" % (stats["max_len"] / 1048576.0))
    print("  >5 MB 行数  : %d" % len(stats["huge"]))
    for ln, n in stats["huge"]:
        print("    第 %d 行: %.2f MB" % (ln, n / 1048576.0))
    print("  耗时        : %.1fs" % (time.time() - t0))
    lo, hi = args.target_mb * 0.98, args.target_mb * 1.02
    if not (lo * 1024 * 1024 <= size <= hi * 1024 * 1024):
        print("  [FAIL] 文件大小偏离目标超过 2%")
        ok = False
    if stats["lines"] < args.min_lines:
        print("  [FAIL] 行数不足")
        ok = False
    if args.huge > 0 and not stats["huge"]:
        print("  [FAIL] 没有超过 5 MB 的单行")
        ok = False
    print('✅ 生成校验通过' if ok else '🔴 生成校验失败')
    return ok


def main(argv: list[str] | None = None) -> None:
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stderr.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser(description="生成超大 CJK 测试文本")
    ap.add_argument("--out", required=True)
    ap.add_argument("--target-mb", type=float, default=100.0)
    ap.add_argument("--min-lines", type=int, default=10_000_000)
    ap.add_argument("--huge", type=int, default=5)
    ap.add_argument("--huge-mb", type=float, default=6.0)
    ap.add_argument("--long", type=int, default=20)
    ap.add_argument("--long-kb-min", type=int, default=32)
    ap.add_argument("--long-kb-max", type=int, default=512)
    ap.add_argument("--eol", default="CRLF", choices=["CRLF", "LF"])
    ap.add_argument("--seed", type=int, default=20261220)
    ap.add_argument("--block-bytes", type=int, default=8 * 1024 * 1024)
    args = ap.parse_args(argv)
    if os.path.exists(args.out):
        sys.exit("目标文件已存在，拒绝覆盖: %s" % args.out)
    sys.exit(0 if generate(args) else 1)


if __name__ == "__main__":
    main()
