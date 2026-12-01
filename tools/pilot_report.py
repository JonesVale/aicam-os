#!/usr/bin/env python3
"""tools/pilot_report.py —— 把一批判定记录变成可评审的试点报告（B-13 的工具侧）

为什么要有这一步：批次跑完只得到一行行 JSON，客户拿到的若是 JSON，评审会变成"你们自己
看吧"。复核这门生意的交付物是"能被人一条条点开的结论 + 每一条都能重算的命令"，
所以报告里每一条 NG 都带着复算命令，而不是只给个百分比。

输入只要两样：--batch 产出的 jsonl，和当时用的规则集文件（用来回填标准名、条款、模板）。
时延从 --batch 的 stderr 摘要里摘，不另外计时（报告不该再引入一个时间源）。

用法：
  python3 tools/pilot_report.py --jsonl out.jsonl --rules rules.txt \
      [--list batch.txt] [--stderr batch.err] [--title 试点批次] -o report.md
"""
import argparse
import json
import os
import re
import sys
from collections import OrderedDict

LIMIT_NG_LIST = 50          # NG 帧全列；超过则只列前 50 条并注明总数


def read_rules(path):
    """读规则集：标准名、每条的编号/度量/阈值/模板/条款。相对路径按规则文件所在目录解析。"""
    base = os.path.dirname(os.path.abspath(path)) or "."
    standard = ""
    rules = OrderedDict()
    with open(path, encoding="utf-8") as fp:
        for raw in fp:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if line.startswith("standard "):
                standard = line[len("standard "):].strip()
                continue
            parts = line.split()
            if len(parts) < 5:
                continue
            rid, metric, limit, tmpl, clause = parts[:5]
            rules[rid] = {
                "metric": metric,
                "limit": float(limit),
                "template": os.path.normpath(os.path.join(base, tmpl)),
                "clause": clause,
            }
    return standard, rules


def read_records(path):
    recs = []
    with open(path, encoding="utf-8") as fp:
        for n, raw in enumerate(fp, 1):
            line = raw.strip()
            if not line:
                continue
            try:
                recs.append(json.loads(line))
            except json.JSONDecodeError as exc:
                raise SystemExit("%s:%d 不是合法 JSON（%s）" % (path, n, exc))
    return recs


def read_list(path):
    """清单里是原始帧路径 + 可选候选后缀；用来把 frame_id 还原成可点开的路径、可复算的框。
    相对路径按清单所在目录解析——与 C 侧 aicam_batch_load 同一口径，
    否则报告里给出的复算命令会指向一个打不开的文件。

    返回 [{"fid": <C 侧的 frame_id>, "path": ..., "roi": ...}]。带 id 的行 fid 是 帧名#id，
    与记录里的 frame_id 逐字相同；正是靠它把「哪一块」的结论指回「哪一张」图。"""
    base = os.path.dirname(path) or "."
    out = []
    with open(path, encoding="utf-8") as fp:
        for raw in fp:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split()
            roi = None
            label = None
            has_suffix = len(parts) > 1 and (parts[1].startswith("roi=") or parts[1].startswith("id="))
            if has_suffix:
                img = parts[0]
                for tok in parts[1:]:
                    if tok.startswith("roi="):
                        roi = tok[4:]
                    elif tok.startswith("id="):
                        label = tok[3:]
            else:
                img = line
            full = img if os.path.isabs(img) else os.path.normpath(os.path.join(base, img))
            fid = os.path.basename(full)
            if label:
                fid = fid + "#" + label
            out.append({"fid": fid, "path": full, "roi": roi})
    return out


def parse_timing(path):
    """从 batch 的 stderr 摘要里取时延；取不到就不写这一节，不编造。"""
    if not path:
        return None
    txt = open(path, encoding="utf-8", errors="replace").read()
    keys = {"per-frame": r"per-frame\s*:\s*(.+)$",
            "scale": r"scale\s*:\s*(.+)$"}
    got = {}
    for k, pat in keys.items():
        m = re.search(pat, txt, re.M)
        if m:
            got[k] = m.group(1).strip()
    return got or None


def pct(vals, q):
    """最近秩百分位，与 C 侧 aicam_batch_percentiles 同口径（不插值）。"""
    if not vals:
        return None
    s = sorted(vals)
    idx = int(round(q * (len(s) - 1)))
    return s[idx]


def pack_id(text):
    """与 C 侧 make_pack_id 同一口径：只保留 [A-Za-z0-9._-]，其余换 '_'。
    两边不一致的话，报告里指出的包名就打不开——那比不指还糟。"""
    s = "".join(c if (c.isascii() and (c.isalnum() or c in "._-")) else "_" for c in str(text))
    return s or "rule"


def find_pack(pack_dir, frame_id, rule_id):
    path = os.path.join(pack_dir, "%s-%s.evp" % (pack_id(frame_id), pack_id(rule_id)))
    return path if os.path.isfile(path) else None


def fmt(x):
    return "—" if x is None else "%.9g" % x


def build(args):
    standard, rules = read_rules(args.rules)
    recs = read_records(args.jsonl)
    frames = read_list(args.list) if args.list else []

    total = len(recs)
    verdicts = OrderedDict((("OK", 0), ("NG", 0), ("HOLD", 0)))
    for r in recs:
        v = str(r.get("verdict", "?"))
        verdicts[v] = verdicts.get(v, 0) + 1

    by_rule = OrderedDict()
    for r in recs:
        rid = str(r.get("rule_id", "?"))
        d = by_rule.setdefault(rid, {"n": 0, "ng": 0, "hold": 0, "m": []})
        d["n"] += 1
        if r.get("verdict") == "NG":
            d["ng"] += 1
        elif r.get("verdict") == "HOLD":
            d["hold"] += 1
        if isinstance(r.get("measured"), (int, float)):
            d["m"].append(float(r["measured"]))

    L = []
    L.append("# %s" % args.title)
    L.append("")
    L.append("| 项 | 值 |")
    L.append("|---|---|")
    L.append("| 标准 | %s |" % (standard or "（规则集未声明 standard 行）"))
    L.append("| 规则集 | `%s` |" % os.path.basename(args.rules))
    L.append("| 结论分布 | OK %d / NG %d / HOLD %d |" %
             (verdicts.get("OK", 0), verdicts.get("NG", 0), verdicts.get("HOLD", 0)))
    # 分母：有候选时按候选数，否则按记录数。用记录数会把"一张图里多出两个候选"变成利好。
    denom = total
    denom_note = ""
    if frames:
        fids = {f["fid"] for f in frames}
        if len(fids) != len({f["path"] for f in frames}) or any("#" in fid for fid in fids):
            denom = len(fids)
            denom_note = "（按候选数）"
    if denom:
        L.append("| NG 率%s | %.2f%% |" % (denom_note, 100.0 * verdicts.get("NG", 0) / denom))
    if frames:
        paths = {f["path"] for f in frames}
        fids = {f["fid"] for f in frames}
        L.append("| 帧数 | %d |" % len(paths))
        if len(fids) != len(paths) or any("#" in fid for fid in fids):
            L.append("| 候选数 | %d |" % len(fids))
        L.append("| 记录数 | %d |" % total)
        if len(fids) != len(paths):
            L.append("")
            L.append("同一帧的多个候选各算一条结论：记录数 = 候选数 × 命中的条款数，"
                     "所以记录数会大于帧数。按帧统计 NG 率时要用候选数作分母，否则一张图里多出来的"
                     "候选会把整批的 NG 率压低。")
    L.append("")
    L.append("HOLD 的含义：依据不足（模板缺失、量值不可比等），按不合格处理但单独计数——"
             "把 HOLD 混进 NG 会把「标准没写清楚」记成「产品判错了」，那是两笔账。")
    L.append("")

    L.append("## 每条规则")
    L.append("")
    L.append("| 编号 | 度量 | 阈值 | 条款 | 命中 | NG | HOLD | measured 最小/中位/最大 |")
    L.append("|---|---|---|---|---|---|---|---|")
    for rid, d in by_rule.items():
        info = rules.get(rid, {})
        L.append("| `%s` | %s | %s | %s | %d | %d | %d | %s / %s / %s |" % (
            rid, info.get("metric", "?"), fmt(info.get("limit")),
            info.get("clause", "?"), d["n"], d["ng"], d["hold"],
            fmt(pct(d["m"], 0.0)), fmt(pct(d["m"], 0.5)), fmt(pct(d["m"], 1.0))))
    L.append("")

    if args.stderr:
        t = parse_timing(args.stderr)
        if t:
            L.append("## 时延")
            L.append("")
            for k, v in t.items():
                L.append("- %s: `%s`" % (k, v))
            L.append("")
            L.append("时延是这批帧的实测，不是模型规格；换机器、换帧型都要重测。")
            L.append("")

    ng = [r for r in recs if r.get("verdict") == "NG"]
    L.append("## NG 清单与复算命令")
    L.append("")
    packs_given = bool(getattr(args, "packs", None))
    pack_of = {}
    missing = []
    if packs_given:
        for r in ng:
            p = find_pack(args.packs, r.get("frame_id", "?"), r.get("rule_id", "?"))
            if p is None:
                missing.append((r.get("frame_id"), r.get("rule_id")))
            pack_of[(r.get("frame_id"), r.get("rule_id"))] = p
        L.append("该批共 %d 条 NG，其中 %d 条带证据包；%s" % (
            len(ng), len(ng) - len(missing),
            "全部可单独递交并离线复现。" if not missing else
            "**缺 %d 份包**（NG 却没有包，评审时无法把「这条为什么 NG」单独递给第三方）。" % len(missing)))
        if missing:
            L.append("")
            L.append("缺包清单：" + "、".join("`%s / %s`" % (f, rid) for f, rid in missing))
        L.append("")
    if not ng:
        L.append("本批无 NG。")
    else:
        L.append("每条都能现场重算：`aicam --rules <规则集> <权重> <帧路径>` 会用同一条管线再判一次，"
                 "输出应与下表逐值相同（复算不一致本身就是一项缺陷，不是「跑快了」）。")
        if packs_given:
            L.append("`--replay` 那一列只凭包重算，不读帧文件：对方拿到包就能自己复核，不需要我们的现场环境。")
        L.append("")
        has_roi = any(r.get("roi") for r in ng)
        head = "| # | 帧 | 规则 | " + ("框 | " if has_roi else "") + "measured | limit | 条款 | 复算命令 |"
        sep = "|---|---|---|" + ("---|" if has_roi else "") + "---|---|---|---|"
        if packs_given:
            L.append(head + " 证据包复现 |")
            L.append(sep + "---|")
        else:
            L.append(head)
            L.append(sep)
        shown = ng[:LIMIT_NG_LIST]
        for i, r in enumerate(shown, 1):
            fid = str(r.get("frame_id", "?"))
            rid = str(r.get("rule_id", "?"))
            path = None
            list_roi = None
            for f in frames:
                if f["fid"] == fid:
                    path, list_roi = f["path"], f["roi"]
                    break
            if path is None:
                # 清单没给（或对不上）就按 fid 当路径：报告宁可给一条可能打不开的命令，
                # 也不把帧名悄悄换成另一张图。
                path = fid
            roi = r.get("roi") or list_roi
            cmd = "%s --rules %s %s %s" % (args.exe, args.rules, args.weights, path)
            if roi:
                cmd += " --roi=%s" % roi
            if packs_given:
                p = pack_of.get((r.get("frame_id"), r.get("rule_id")))
                tmpl = rules.get(rid, {}).get("template", "<模板>")
                if p:
                    # 轻包不存原帧：把清单里的帧路径一起给出，报告里的命令才能直接跑。
                    # 全包多给一个帧参数无副作用（包里已有帧），所以不做两种写法。
                    replay = "%s --replay %s %s %s" % (args.exe, p, args.weights, tmpl)
                    if path:
                        replay += " " + path
                else:
                    replay = "缺包"
                L.append("| %d | `%s` | `%s` | %s%s | %s | %s | `%s` | %s |" % (
                    i, fid, rid, (("`%s` | " % roi) if has_roi else ""),
                    fmt(r.get("measured")), fmt(r.get("limit")),
                    r.get("clause", "?"), cmd,
                    ("`%s`" % replay) if p else "**缺包**"))
            else:
                L.append("| %d | `%s` | `%s` | %s%s | %s | %s | `%s` |" % (
                    i, fid, rid, (("`%s` | " % roi) if has_roi else ""),
                    fmt(r.get("measured")), fmt(r.get("limit")),
                    r.get("clause", "?"), cmd))
        if len(ng) > len(shown):
            L.append("")
            L.append("（共 %d 条 NG，上表列前 %d 条；完整列表见 `%s`。）" %
                     (len(ng), len(shown), os.path.basename(args.jsonl)))
    L.append("")
    L.append("## 这批结论的边界")
    L.append("")
    L.append("- 本报告记录的是「按这份规则集、这份权重、这条管线算出来的结论」，不含裁决权。")
    L.append("- 有 NG 不等于对方判错：要先确认规则集与对方的成文标准逐条对齐（含条款号）。")
    L.append("- 复现的前提是同一权重文件与同一份规则集；两者任一变动，历史结论不可直接对比。")
    return "\n".join(L) + "\n"


def main():
    ap = argparse.ArgumentParser(description="把一批判定记录生成可评审的试点报告")
    ap.add_argument("--jsonl", required=True, help="--batch 产出的 jsonl")
    ap.add_argument("--rules", required=True, help="当时用的规则集文件")
    ap.add_argument("--list", help="批次清单，用于把 frame_id 还原成帧路径")
    ap.add_argument("--stderr", help="--batch 的 stderr（取时延摘要）")
    ap.add_argument("--weights", default="<权重>.aicw", help="报告里复算命令用的权重路径")
    ap.add_argument("--packs", help="--batch 的 packdir；给了则在 NG 清单里挂证据包与 --replay 命令")
    ap.add_argument("--exe", default="build/bin/aicam", help="报告里复算命令的可执行文件路径")
    ap.add_argument("--title", default="试点批次判定报告")
    ap.add_argument("-o", "--out", help="输出 Markdown；缺省打到 stdout")
    args = ap.parse_args()

    text = build(args)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as fp:
            fp.write(text)
        print("report: %s (%d 行)" % (args.out, text.count("\n")), file=sys.stderr)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
