#!/usr/bin/env python3
"""tools/evp_audit.py —— 验收 A4 的工具侧：随机抽包 → 逐份校验 → 逐份离线复现

现场验收的 A4 是"随机抽 5 份包，--verify 通过且 --replay 九项一致"。抽签这件事必须
可复述：用固定种子随机抽，谁都能按同一个种子抽出同一批包；抽完把每份的 SHA-256、
校验结论、复现结论写成一页，签字后就地归档。

三条口径：
  1. 抽样用 `random.Random(seed)`，种子写进报告——不接受"我随手挑了几份"；
  2. 先整体 --verify 一次（拦坏包），再逐份 --replay（重算前向并逐项比）；
  3. 复现必须出现"复现一致（9 项）"才算过；出现差异、补充原帧、包损坏都算不通过，
     不因"其余几份都好"而放过。

用法：
  tools/evp_audit.py --packs DIR --weights W --template T [--sample 5] [--seed 20261204] \
      [--aicam build/bin/aicam] -o 抽查记录.md

退出码：0 全过；1 有包不过；2 输入不成立。
"""
import argparse
import hashlib
import os
import random
import subprocess
import sys
import time

DEF_AIC = "build/bin/aicam"


def die(msg, code=2):
    sys.stderr.write("evp-audit: %s\n" % msg)
    sys.exit(code)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for c in iter(lambda: fh.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def run(argv):
    t0 = time.perf_counter()
    p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return p.returncode, p.stdout.decode("utf-8", "replace"), (time.perf_counter() - t0) * 1000.0


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--packs", required=True)
    ap.add_argument("--weights", required=True)
    ap.add_argument("--template", required=True)
    ap.add_argument("--sample", type=int, default=5)
    ap.add_argument("--seed", type=int, default=20261204)
    ap.add_argument("--aicam", default=DEF_AIC)
    ap.add_argument("-o", "--out", default="抽查记录.md")
    a = ap.parse_args(argv)

    if not os.path.isdir(a.packs):
        die("包目录不存在：%s" % a.packs)
    for p in (a.weights, a.template, a.aicam):
        if not os.path.isfile(p):
            die("文件不存在：%s" % p)
    packs = sorted(f for f in os.listdir(a.packs) if f.endswith(".evp"))
    if not packs:
        die("包目录里没有 .evp：%s" % a.packs)
    n = min(a.sample, len(packs))
    picked = random.Random(a.seed).sample(packs, n)

    rows = []
    fail = 0
    # 先整体校验：坏包要在这里就被点名，而不是等到复现阶段报一堆看不懂的错
    rc_all, out_all, _ = run([a.aicam, "--verify", a.packs])
    rows.append(("整目录校验", "--verify packs/", rc_all, out_all.strip().splitlines()[-1] if out_all.strip() else ""))
    if rc_all != 0:
        fail = 1

    for fn in picked:
        full = os.path.join(a.packs, fn)
        dig = sha256(full)
        t0 = time.perf_counter()
        rc, out, _ms = run([a.aicam, "--replay", full, a.weights, a.template])
        wall = (time.perf_counter() - t0) * 1000.0
        ok = rc == 0 and "复现一致（9 项）" in out
        if not ok:
            fail = 1
        tail = ""
        for line in out.strip().splitlines():
            if "result" in line or "差异" in line:
                tail = line.strip()
        rows.append((fn, dig[:16] + "…", rc, "%s（%.0f ms）" % (tail or "无 result 行", wall)))

    lines = ["# 证据包随机抽查记录（验收 A4）", ""]
    lines.append("包目录：`%s`　共 %d 份　抽样 %d 份　种子 `%d`　机器：%s"
                 % (a.packs, len(packs), n, a.seed, os.uname().machine))
    lines.append("")
    lines.append("抽样可复述：同一目录、同一种子，任何人抽出的都是同一批。复现命令写在每行后面。")
    lines.append("")
    lines.append("| 对象 | SHA-256（前 16） | rc | 结论 |")
    lines.append("| --- | --- | --- | --- |")
    for name, dig, rc, note in rows:
        lines.append("| %s | `%s` | %d | %s |" % (name, dig, rc, note))
    lines.append("")
    lines.append("复现命令模板：`aicam --replay <包> %s %s`" % (a.weights, a.template))
    lines.append("")
    lines.append("结论：**%s**。" % ("抽查全过" if fail == 0 else "抽查不通过"))
    if fail:
        lines.append("")
        lines.append("不通过的包不要删、不要重打；原样连日志一起交回，失败本身就是有效结果。")

    with open(a.out, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")
    print("evp-audit: %s（%d/%d，种子 %d，%s）"
          % (a.out, n, len(packs), a.seed, "PASS" if fail == 0 else "FAIL"))
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
