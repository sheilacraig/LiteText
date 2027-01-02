# -*- coding: utf-8 -*-
"""统计 CJK 大文件的硬指标（按字节流式扫描，不整体载入内存）。

用法:
    python bench/check_cjk_bigfile.py <文件> [--min-lines 10000000] [--huge-threshold 5242880] [--min-bytes N]

输出：字节数、行数、最长行、超过阈值的长行数量与位置、非 CJK 字符数。
任一硬指标不达标时以退出码 1 结束。
"""

import argparse
import codecs
import io
import sys

CHUNK = 64 << 20
CJK_LO = 0x4E00
CJK_HI = 0x9FFF


class Scanner:
    def __init__(self, huge_threshold: int) -> None:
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

    def _end_line(self, strip_cr: bool = True) -> None:
        n = self.cur - (1 if (strip_cr and self.prev_cr) else 0)
        line_no = self.end_line + 1
        if n > self.max_line:
            self.max_line = n
        if n > self.huge_threshold:
            self.huge.append((line_no, n))
        self.end_line = line_no
        self.cur = 0
        self.prev_cr = False

    def feed(self, block: bytes) -> None:
        if not block:
            return
        self.size += len(block)
        breaks = block.count(b"\n")
        pairs = block.count(b"\r\n") + int(self.prev_cr and block.startswith(b"\n"))
        self.lines += breaks
        self.crlf += pairs
        self.lf += breaks - pairs
        parts = block.split(b"\n")
        last = parts.pop()
        for seg in parts:
            self.cur += len(seg)
            if seg:
                self.prev_cr = seg.endswith(b"\r")
            self._end_line()
        self.cur += len(last)
        self.prev_cr = last.endswith(b"\r")

    def finish(self) -> "Scanner":
        if self.cur:
            self.lines += 1
            self._end_line(strip_cr=False)
        return self


def scan_safe(path: str, huge_threshold: int) -> tuple[Scanner, int]:
    """按块增量解码 UTF-8，末行没有换行符时也校验所有字符。"""
    sc = Scanner(huge_threshold)
    bad: set[str] = set()
    decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
    with io.FileIO(path, "rb") as f:
        while True:
            block = f.read(CHUNK)
            sc.feed(block)
            for char in set(decoder.decode(block, final=not block)):
                if not CJK_LO <= ord(char) <= CJK_HI and char not in "\r\n\t \u3000，、。；：？！…—“”‘’（）《》「」":
                    bad.add(char)
            if not block:
                break
    return sc.finish(), len(bad)


def main(argv: list[str] | None = None) -> int:
    sys.stdout.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--min-lines", type=int, default=10_000_000)
    ap.add_argument("--huge-threshold", type=int, default=5 * 1024 * 1024)
    ap.add_argument("--min-bytes", type=int, default=0)
    args = ap.parse_args(argv)
    sc, bad = scan_safe(args.path, args.huge_threshold)
    ok = True
    print("📄 文件 %s" % args.path)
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
    print('✅ 校验通过' if ok else '🔴 校验失败')
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
