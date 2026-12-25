# -*- coding: utf-8 -*-
"""统计 CJK 大文件的硬指标（按字节流式扫描，不整体载入内存）。

用法:
    python bench/check_cjk_bigfile.py <文件> [--min-lines 10000000] [--huge-threshold 5242880] [--min-bytes N]

输出：字节数、行数、最长行、超过阈值的长行数量与位置、非 CJK 字符数。
任一硬指标不达标时以退出码 1 结束。
"""

import argparse
import sys

CHUNK = 64 << 20
CJK_LO = 0x4E00
CJK_HI = 0x9FFF


class Scanner:
    def __init__(self, huge_threshold):
        self.huge_threshold = huge_threshold
        self.size = 0
        self.lines = 0
        self.cur = 0  # 当前行字节数（不含 CR）
        self.prev_cr = False  # 上一块末尾是否为 CR
        self.max_line = 0
        self.huge = []  # (行号, 字节数)
        self.end_line = 0
        self.crlf = 0
        self.lf = 0

    def _end_line(self):
        n = self.cur - (1 if self.prev_cr else 0)
        line_no = self.end_line + 1
        if n > self.max_line:
            self.max_line = n
        if n > self.huge_threshold:
            self.huge.append((line_no, n))
        self.end_line = line_no
        self.cur = 0

    def feed(self, block):
        self.size += len(block)
        self.lines += block.count(b"\n")
        self.crlf += block.count(b"\r\n")
        self.lf += block.count(b"\n")
        parts = block.split(b"\n")
        last = parts.pop()
        for seg in parts:
            self.cur += len(seg)
            self.prev_cr = seg.endswith(b"\r")
            self._end_line()
        self.cur += len(last)
        self.prev_cr = last.endswith(b"\r")

    def finish(self):
        if self.cur:
            self._end_line()
        return self


def scan_safe(path, huge_threshold):
    """UTF-8 解码以行边界对齐，避免块边界截断多字节字符。"""
    sc = Scanner(huge_threshold)
    bad = 0
    carry = b""
    with open(path, "rb") as f:
        while True:
            block = f.read(CHUNK)
            if not block:
                break
            sc.feed(block)
            data = carry + block
            cut = data.rfind(b"\n")
            if cut < 0:
                carry = data
                continue
            raw, carry = data[: cut + 1], data[cut + 1 :]
            try:
                text = raw.decode("utf-8")
            except UnicodeDecodeError:
                bad += 1
                text = raw.decode("utf-8", "replace")
            for o in set(map(ord, text)):
                if (CJK_LO <= o <= CJK_HI) or chr(o) in "\r\n\t \u3000" or chr(o) in "，、。；：？！…—“”‘’（）《》「」":
                    continue
                bad += 1
    if carry:
        bad += 1
    sc.finish()
    return sc, bad


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--min-lines", type=int, default=10_000_000)
    ap.add_argument("--huge-threshold", type=int, default=5 * 1024 * 1024)
    ap.add_argument("--min-bytes", type=int, default=0)
    args = ap.parse_args(argv)
    sc, bad = scan_safe(args.path, args.huge_threshold)
    ok = True
    print("文件          : %s" % args.path)
    print("大小          : %.2f MB (%d 字节)" % (sc.size / 1048576.0, sc.size))
    print("行数          : %d  [%s] 门槛 %d" % (sc.lines, "OK" if sc.lines >= args.min_lines else "FAIL", args.min_lines))
    ok &= sc.lines >= args.min_lines
    print("换行          : CRLF %d / LF %d" % (sc.crlf, sc.lf))
    print("最长行        : %.2f MB" % (sc.max_line / 1048576.0))
    print(">%.1f MB 行数 : %d  [%s]" % (args.huge_threshold / 1048576.0, len(sc.huge), "OK" if sc.huge else "FAIL"))
    ok &= bool(sc.huge)
    for ln, n in sc.huge:
        print("    第 %d 行: %.2f MB" % (ln, n / 1048576.0))
    print("非 CJK 字符种 : %d  [%s]" % (bad, "OK" if bad == 0 else "FAIL"))
    ok &= bad == 0
    if args.min_bytes:
        print("字节门槛      : %d  [%s]" % (args.min_bytes, "OK" if sc.size >= args.min_bytes else "FAIL"))
        ok &= sc.size >= args.min_bytes
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
