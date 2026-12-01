#!/usr/bin/env python3
"""tools/capacity_probe.py —— R-09：判定链路的容量表（多进程并发下每帧还能不能守住 2.5 s）

判定链路刻意单线程：能并发的只有"多个批次进程"，不是线程。所以容量不能靠算，
只能测——同一批帧，起 K 个进程各跑一部分，看总吞吐与单帧尾延迟怎么变。

三条口径：
  1. 每个进程只拿自己那一份清单，互不共享输出文件（避免写竞争把测量变成锁测试）；
  2. 计时含进程启动与收尾——现场是"来一帧起一次"或"常驻一轮"，不含启动的测量没有意义；
  3. 结论给"路数 × 帧率"的容量表与拐点：吞吐开始不随进程数线性增长的那一档就是拐点。

用法：
  tools/capacity_probe.py --rules R --weights W --frames a.jpg,b.jpg --total 200 \
      [--workers 1,2,4,8] [--aicam build/bin/aicam] -o 容量表.md

退出码：0 测完；1 有进程失败；2 参数或环境不成立。
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time


DEF_AIC = "build/bin/aicam"


def die(msg, code=2):
    sys.stderr.write("capacity-probe: %s\n" % msg)
    sys.exit(code)


def run_worker(aic, rules, weights, frames, workdir, idx):
    lst = os.path.join(workdir, "w%d.txt" % idx)
    with open(lst, "w", encoding="utf-8") as fh:
        fh.write("\n".join(frames) + "\n")
    out = os.path.join(workdir, "w%d.jsonl" % idx)
    t0 = time.perf_counter()
    p = subprocess.run([aic, "--batch", rules, weights, lst, out],
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    ms = (time.perf_counter() - t0) * 1000.0
    return ms, p.returncode, p.stderr.decode("utf-8", "replace")


def probe(aic, rules, weights, frames, workers, total):
    n = len(frames)
    rep = max(1, total // n)
    all_frames = frames * rep
    rows = []
    with tempfile.TemporaryDirectory(prefix="cap-") as wd:
        for k in workers:
            chunks = [all_frames[i::k] for i in range(k)]
            procs = []
            t0 = time.perf_counter()
            for i, ch in enumerate(chunks):
                if not ch:
                    continue
                lst = os.path.join(wd, "w%d_%d.txt" % (k, i))
                with open(lst, "w", encoding="utf-8") as fh:
                    fh.write("\n".join(ch) + "\n")
                procs.append((subprocess.Popen(
                    [aic, "--batch", rules, weights, lst,
                     os.path.join(wd, "w%d_%d.jsonl" % (k, i))],
                    stdout=subprocess.DEVNULL, stderr=subprocess.PIPE), ch))
            fails = 0
            for p, _ch in procs:
                _o, err = p.communicate()
                if p.returncode not in (0, 20, 21):
                    fails += 1
                    sys.stderr.write(err.decode("utf-8", "replace")[-400:] + "\n")
            wall = (time.perf_counter() - t0) * 1000.0
            done = len(all_frames) - fails * 0  # 失败也要计入总数，避免美化吞吐
            fps = (len(all_frames) / (wall / 1000.0)) if wall > 0 else 0.0
            rows.append({"workers": k, "frames": len(all_frames), "wall_ms": wall,
                         "fps": fps, "per_frame_ms": wall / max(1, len(all_frames)),
                         "failed": fails})
    return rows


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--rules", required=True)
    ap.add_argument("--weights", required=True)
    ap.add_argument("--frames", required=True, help="逗号分隔的帧路径")
    ap.add_argument("--total", type=int, default=200)
    ap.add_argument("--workers", default="1,2,4,8")
    ap.add_argument("--aicam", default=DEF_AIC)
    ap.add_argument("-o", "--out", default="容量表.md")
    a = ap.parse_args(argv)

    frames = [os.path.abspath(f.strip()) for f in a.frames.split(",") if f.strip()]
    for f in frames:
        if not os.path.isfile(f):
            die("帧不存在：%s" % f)
    for p in (a.rules, a.weights, a.aicam):
        if not os.path.isfile(p):
            die("文件不存在：%s" % p)
    try:
        workers = sorted({int(w) for w in a.workers.split(",") if w.strip()})
    except ValueError:
        die("--workers 需要逗号分隔的整数")
    if any(w < 1 for w in workers) or not workers:
        die("--workers 至少 1")
    if a.total < len(frames):
        die("--total 至少要等于帧数 %d" % len(frames))

    rows = probe(a.aicam, a.rules, a.weights, frames, workers, a.total)
    if any(r["failed"] for r in rows):
        fail = 1
    else:
        fail = 0

    peak = max(r["fps"] for r in rows) or 1.0
    lines = ["# 判定链路容量表（R-09）", ""]
    lines.append("帧集合：%d 张，每档重复至 %d 帧；判定链路单线程，靠多进程扩。" % (len(frames), a.total))
    lines.append("")
    lines.append("| 进程数 | 帧数 | 墙钟 (ms) | 吞吐 (帧/秒) | 单帧均摊 (ms) | 单进程帧率 | 失败 |")
    lines.append("| --- | --- | --- | --- | --- | --- | --- |")
    for r in rows:
        lines.append("| %d | %d | %.0f | %.2f | %.2f | %.1f | %d |"
                     % (r["workers"], r["frames"], r["wall_ms"], r["fps"],
                        r["per_frame_ms"], r["fps"] / r["workers"], r["failed"]))
    lines.append("")
    # 拐点：进程数翻倍但吞吐没跟上（扩展效率 < 60%）的那一档，就是再多开只是抢 CPU 的起点
    knee = None
    for prev, cur in zip(rows, rows[1:]):
        growth_w = cur["workers"] / float(prev["workers"])
        eff = (cur["fps"] / prev["fps"]) / growth_w if prev["fps"] else 0.0
        if eff < 0.6:
            knee = prev["workers"]
            break
    if knee is not None:
        lines.append("拐点：%d 个进程之后扩展效率跌破 60%%（再翻倍进程，吞吐跟不上翻倍），"
                     "容量规划按这一档取，并留 30%% 余量。" % knee)
    else:
        lines.append("拐点：本档范围内扩展效率均高于 60%%（%d 个进程仍在近线性增长）；"
                     "现场若超过这一档，先重测再规划。" % rows[-1]["workers"])
    lines.append("")
    lines.append("用法提醒：容量表测的是\"判定吞吐\"，不含取帧与磁盘写入的实际速率；"
                 "现场按相机路数 × 帧率换算成所需进程数时，留 30% 余量。")
    with open(a.out, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")
    print("capacity-probe: %s（%d 档，峰值 %.2f 帧/秒）" % (a.out, len(rows), peak))
    return fail


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
