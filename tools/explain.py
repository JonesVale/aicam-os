#!/usr/bin/env python3
"""tools/explain.py —— 评审会现场问答：这条为什么 NG / 差多少 / 证据在哪

评审时最常被问的三句话：
  1. 这条为什么判 NG？
  2. 差多少？
  3. 证据包在哪，能不能当场复现？

记录里已经有答案（measured / limit / 包名），但翻 jsonl 找一行不是评审该做的事。
这个工具按帧号或条款过滤，把三句话一次答完，并可选当场校验 + 复现该包。

三条口径：
  - 余量按方向算：`>=` 类条款看 measured - limit，`<=` 类看 limit - measured；
    显示成"超出/尚余 x"，不写"接近阈值"这类没法判的话；
  - 包路径找不到就明说"缺包"，不拿别的包顶；
  - 复现结果原样引用引擎输出，不在工具里二次判断。

用法：
  tools/explain.py --jsonl out.jsonl --rules rules.txt [--packs DIR] \
      [--frame a.jpg#mid] [--rule R-4.2.2-l2] [--weights W --template T] \
      [-o 说明.md]

退出码：0 找到并输出；1 没有匹配记录；2 输入不成立。
"""
import argparse
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pilot_report as pr  # noqa: E402


def find_pack(pack_dir, frame_id, rule_id):
    if not pack_dir or not os.path.isdir(pack_dir):
        return None
    fid = frame_id.replace("#", "_")
    for fn in sorted(os.listdir(pack_dir)):
        if not fn.endswith(".evp"):
            continue
        if fid in fn and rule_id in fn:
            return os.path.join(pack_dir, fn)
    return None


def margin(rec):
    m, lim = rec.get("measured"), rec.get("limit")
    if not isinstance(m, (int, float)) or not isinstance(lim, (int, float)):
        return None
    cmp_ = str(rec.get("cmp", ">="))
    return (m - lim) if cmp_.startswith(">") else (lim - m)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--jsonl", required=True)
    ap.add_argument("--rules", required=True)
    ap.add_argument("--packs", default="")
    ap.add_argument("--frame", default="", help="帧号，支持子串（如 a.jpg#mid）")
    ap.add_argument("--rule", default="", help="规则编号，支持子串")
    ap.add_argument("--weights", default="")
    ap.add_argument("--template", default="")
    ap.add_argument("--aicam", default="build/bin/aicam")
    ap.add_argument("-o", "--out", default="")
    a = ap.parse_args(argv)

    for p in (a.jsonl, a.rules):
        if not os.path.isfile(p):
            sys.stderr.write("explain: 文件不存在 %s\n" % p)
            return 2
    standard, rules = pr.read_rules(a.rules)
    recs = pr.read_records(a.jsonl)
    hit = [r for r in recs
           if (not a.frame or a.frame in str(r.get("frame_id", "")))
           and (not a.rule or a.rule in str(r.get("rule_id", "")))]
    if not hit:
        sys.stderr.write("explain: 没有匹配记录（frame=%r rule=%r，共 %d 条）\n"
                         % (a.frame, a.rule, len(recs)))
        return 1

    L = ["# 判定说明", ""]
    L.append("标准：%s　·　记录：`%s`　·　匹配 %d 条" % (standard or "（未声明）",
                                                os.path.basename(a.jsonl), len(hit)))
    L.append("")
    for r in hit:
        fid, rid = str(r.get("frame_id", "?")), str(r.get("rule_id", "?"))
        info = rules.get(rid, {})
        L.append("## %s　/　%s（条款 %s）" % (fid, rid, r.get("clause", info.get("clause", "?"))))
        L.append("")
        L.append("- 结论：**%s**" % r.get("verdict", "?"))
        L.append("- 实测 / 阈值：`%s` / `%s`（%s）"
                 % (pr.fmt(r.get("measured")), pr.fmt(r.get("limit")), info.get("metric", "?")))
        mg = margin(r)
        if mg is not None:
            # margin 的定义是"离触发还差多少"：>=0 表示已经越过阈值，<0 表示尚有余量
            if mg >= 0:
                L.append("- 余量：**已越过阈值 %s**（按 %s 方向算）" % (pr.fmt(mg), r.get("cmp", ">=")))
            else:
                L.append("- 余量：**尚余 %s**（按 %s 方向算）" % (pr.fmt(-mg), r.get("cmp", ">=")))
        if r.get("roi"):
            L.append("- 框：`%s`" % r["roi"])
        L.append("- 摘要：frame_hash `%s`　tensor_chain `%s`" % (r.get("frame_hash"), r.get("tensor_chain")))
        if r.get("weight_sha256"):
            L.append("- 权重指纹：`%s`" % r["weight_sha256"])
        p = find_pack(a.packs, fid, rid)
        if p:
            L.append("- 证据包：`%s`" % p)
            if a.aicam and os.path.isfile(a.aicam):
                vr = subprocess.run([a.aicam, "--verify", p], stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT)
                L.append("- 校验：%s" % ("通过" if vr.returncode == 0 else "**不通过**"))
                if a.weights and a.template:
                    rp = subprocess.run([a.aicam, "--replay", p, a.weights, a.template],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                    tail = [ln for ln in rp.stdout.decode("utf-8", "replace").splitlines()
                            if "result" in ln or "差异" in ln]
                    L.append("- 复现：%s（rc=%d）" % (tail[-1].strip() if tail else "无 result 行",
                                              rp.returncode))
        else:
            L.append("- 证据包：**缺包**（该条结论没有对应证据，评审时应要求补跑）")
        L.append("")

    L.append("说明：余量是线性差值，只回答\"差多少\"；是否判 NG 以结论字段为准，不在这里重判。")
    text = "\n".join(L) + "\n"
    if a.out:
        with open(a.out, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(text)
        print("explain: %s（%d 条）" % (a.out, len(hit)))
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
