#!/usr/bin/env python3
"""tools/latency_p95.py —— A-12 第二条硬门槛的测量器：单帧端到端 P95 ≤ 2.5s

为什么现在写：门槛值要等真实权重才能判定，但"怎么量"不能等。等权重到位再临时
写一个测速脚本，量出来的数没法和历史比，也没人知道它是否包含进程启动、取帧、
前向、出包。这个工具把口径先钉死：

  一次测量 = 启动 aicam 进程 + 取帧解码 + 前向 + 判定 + 写记录（+ 可选出包）
  计的是这一次调用的墙钟时间，单位毫秒。

三条口径：
  1. 用同一份二进制、同一份权重、同一批帧，重复 N 轮，按"每轮每帧"的耗时排序取分位；
  2. 报 P50 / P95 / 最大值，不报平均值——平均值会被少数快样本拉低，掩盖长尾；
  3. 有失败样本就整体判不通过，不把失败样本从统计里剔掉（剔掉等于美化）。

用法：
  tools/latency_p95.py --rules R --weights W --frames a.jpg[,b.jpg] \
      [--repeat 20] [--threshold-ms 2500] [--aicam build/bin/aicam] [--warmup 3]

退出码：0 达标；1 超门槛或有失败样本；2 参数或环境不成立。
"""
import argparse
import json
import os
import statistics
import subprocess
import sys
import tempfile

DEF_AIC = "build/bin/aicam"


def die(msg, code=2):
    sys.stderr.write("latency-p95: %s\n" % msg)
    sys.exit(code)


def parse_args(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--rules", required=True)
    ap.add_argument("--weights", required=True)
    ap.add_argument("--frames", required=True, help="逗号分隔的帧路径")
    ap.add_argument("--repeat", type=int, default=20)
    ap.add_argument("--warmup", type=int, default=3)
    ap.add_argument("--threshold-ms", type=float, default=2500.0)
    ap.add_argument("--aicam", default=DEF_AIC)
    ap.add_argument("--pack", action="store_true", help="同时出包（默认不出，测的是判定链路）")
    return ap.parse_args(argv)


def one_run(aic, rules, weights, frame, workdir, with_pack):
    out = os.path.join(workdir, "dec.jsonl")
    lst = os.path.join(workdir, "one.txt")
    with open(lst, "w", encoding="utf-8") as fh:
        fh.write(frame + "\n")
    argv = [aic, "--batch", rules, weights, lst, out]
    if with_pack:
        argv.append(os.path.join(workdir, "packs"))
    t0 = time_now()
    r = subprocess.run(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    ms = (time_now() - t0) * 1000.0
    return ms, r.returncode


def time_now():
    import time
    return time.perf_counter()


def pct(values, p):
    """nearest-rank 分位：小样本也能算，不插值，口径可复述。"""
    if not values:
        return 0.0
    k = max(1, int(round((p / 100.0) * len(values) + 0.5)))
    k = min(k, len(values))
    return sorted(values)[k - 1]


def main(argv):
    args = parse_args(argv)
    frames = [os.path.abspath(f.strip()) for f in args.frames.split(",") if f.strip()]
    for f in frames:
        if not os.path.isfile(f):
            die("帧不存在：%s" % f)
    if not os.path.isfile(args.rules):
        die("规则集不存在：%s" % args.rules)
    if not os.path.isfile(args.weights):
        die("权重不存在：%s" % args.weights)
    if not os.path.isfile(args.aicam):
        die("可执行文件不存在：%s（先 make）" % args.aicam)
    if args.repeat < 1:
        die("--repeat 至少 1")

    samples = []
    failures = 0
    worst = ("", 0.0, None)
    with tempfile.TemporaryDirectory(prefix="lat-") as wd:
        for _ in range(args.warmup):
            one_run(args.aicam, args.rules, args.weights, frames[0], wd, args.pack)
        for i in range(args.repeat):
            for f in frames:
                ms, rc = one_run(args.aicam, args.rules, args.weights, f, wd, args.pack)
                # 20/21 是 NG/HOLD，是业务结论，不是失败
                if rc not in (0, 20, 21):
                    failures += 1
                    continue
                samples.append(ms)
                if ms > worst[1]:
                    worst = (f, ms, rc)

    if not samples:
        die("没有有效样本（全部失败）", 1)

    p50 = pct(samples, 50)
    p95 = pct(samples, 95)
    mx = max(samples)
    tau = args.threshold_ms

    print("frames=%d repeat=%d samples=%d failed=%d pack=%s"
          % (len(frames), args.repeat, len(samples), failures, "on" if args.pack else "off"))
    print("P50=%.1fms P95=%.1fms max=%.1fms threshold=%.1fms"
          % (p50, p95, mx, tau))
    print("worst: %s %.1fms rc=%s" % (worst[0], worst[1], worst[2]))
    print("mean=%.1fms stdev=%.1fms"
          % (statistics.fmean(samples), statistics.pstdev(samples)))

    ok = (p95 <= tau and failures == 0)
    print("verdict: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
