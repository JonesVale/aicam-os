#!/usr/bin/env python3
"""tools/reconcile.py —— 两份判定记录对账（复核业务真正的产出）

客户买的不是"覆盖率"，是"分歧清单"：同一帧、同一把标准，我们判 NG、对方判 OK（或反之），
差在哪条条款、我们量到多少、阈值多少。这个脚本只做对账这一件事：

    python3 tools/reconcile.py --ours rec.jsonl --theirs theirs.csv -o report.md

输入口径：
  --ours   本系统的判定记录（JSONL，schema=aicam.decision/1，一行一条"帧×条款"）
  --theirs 对方的结论（JSONL 或 CSV），至少要 frame_id 与 verdict；
           有 rule_id 就按"帧×条款"配对，没有就按"帧"配对（多数第三方只按帧给结论）
  --packs  可选：批次出的证据包目录。给了以后每条分歧后面挂上"包 + 一条可直接执行的
           --replay 命令"，缺包直接写"缺包"——分歧清单的价值在于每一条都能被对方自己重算。

不猜的东西：量值、阈值只取自我们的记录（对方的量值口径不同，混在一张表里会被当成同一把尺子）；
对方缺的帧不补、不对齐，单独列出——"没给结论"和"给了 OK"是两件事。

退出码：0 无分歧且无缺帧；2 有分歧或缺帧（可用于 CI/交付前检查）；1 输入不合法。
"""
import argparse
import csv
import json
import os
import sys

FIELDS = ("frame_id", "rule_id", "verdict", "clause", "measured", "limit")


def pack_id(text):
    """与 C 侧 make_pack_id、pilot_report.pack_id 同一口径：只保留 [A-Za-z0-9._-]。
    两边不一致的话，清单里指出的包名就打不开——那比不指还糟。"""
    s = "".join(c if (c.isascii() and (c.isalnum() or c in "._-")) else "_" for c in str(text))
    return s or "rule"


def find_pack(pack_dir, frame_id, rule_id):
    path = os.path.join(pack_dir, "%s-%s.evp" % (pack_id(frame_id), pack_id(rule_id)))
    return path if os.path.isfile(path) else None


def read_frames(path):
    """帧清单：frame_id → 可点开的路径。相对路径按清单所在目录解析，
    与 C 侧 aicam_batch_load 同一口径；口径不一致时命令会指向打不开的文件。"""
    base = os.path.dirname(path) or "."
    m = {}
    with open(path, encoding="utf-8") as fp:
        for raw in fp:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            p = line if os.path.isabs(line) else os.path.normpath(os.path.join(base, line))
            m.setdefault(os.path.basename(p), p)
    return m


def read_rule_templates(path):
    """规则集里"编号 → 模板路径"（相对规则文件所在目录解析，与 C 侧同一口径）。
    只取模板，不判断规则是否合法——合法性由 aicam --rules 负责，这里做的是拼命令。"""
    base = os.path.dirname(path) or "."
    m = {}
    with open(path, encoding="utf-8") as fp:
        for raw in fp:
            line = raw.strip()
            if not line or line.startswith("#") or line.startswith("standard "):
                continue
            parts = line.split()
            if len(parts) < 4:
                continue
            tmpl = parts[3]
            m[parts[0]] = tmpl if os.path.isabs(tmpl) else os.path.normpath(
                os.path.join(base, tmpl))
    return m


def load_jsonl(path):
    rows = []
    with open(path, "r", encoding="utf-8") as f:
        for lineno, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError as exc:
                raise SystemExit("%s:%d 不是合法 JSON（%s）" % (path, lineno, exc))
            if not isinstance(obj, dict):
                raise SystemExit("%s:%d 不是对象" % (path, lineno))
            rows.append(obj)
    return rows


def load_theirs(path):
    """JSONL 或 CSV 自动识别：先看首个非空字符，'{' 走 JSONL，否则按 CSV 带表头。"""
    with open(path, "r", encoding="utf-8") as f:
        head = ""
        for line in f:
            if line.strip():
                head = line.strip()
                break
    if head.startswith("{"):
        return load_jsonl(path)

    rows = []
    with open(path, "r", encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f)
        if reader.fieldnames is None:
            raise SystemExit("%s 没有表头（CSV 需要 frame_id,verdict）" % path)
        # 列名容忍大小写与空格：第三方导出的表头往往不是我们写的那个样子
        cols = {c.strip().lower(): c for c in reader.fieldnames}
        if "frame_id" not in cols or "verdict" not in cols:
            raise SystemExit("%s 缺少 frame_id 或 verdict 列（现有：%s）"
                             % (path, ",".join(reader.fieldnames)))
        for r in reader:
            obj = {
                "frame_id": (r.get(cols["frame_id"]) or "").strip(),
                "verdict": (r.get(cols["verdict"]) or "").strip().upper(),
            }
            if "rule_id" in cols:
                obj["rule_id"] = (r.get(cols["rule_id"]) or "").strip()
            rows.append(obj)
    return rows


def norm_verdict(v):
    v = (v or "").strip().upper()
    return v if v in ("OK", "NG", "HOLD") else "?"


def key_of(rec, per_rule):
    fid = rec.get("frame_id", "")
    if per_rule:
        return (fid, rec.get("rule_id", ""))
    return (fid, "")


def fmt(x):
    if x is None or x == "":
        return "-"
    try:
        return "%.6g" % float(x)
    except (TypeError, ValueError):
        return str(x)


def main():
    ap = argparse.ArgumentParser(description="两份判定记录对账：分歧清单、分歧率、缺帧")
    ap.add_argument("--ours", required=True, help="本系统判定记录（JSONL）")
    ap.add_argument("--theirs", required=True, help="对方结论（JSONL 或 CSV）")
    ap.add_argument("--title", default="判定对账")
    ap.add_argument("-o", "--out", help="输出 Markdown 报告（默认打印到标准输出）")
    ap.add_argument("--csv", dest="csv_out", help="同时输出分歧清单 CSV（便于进台账）")
    ap.add_argument("--packs", help="证据包目录：给了就给每条分歧挂包与 --replay 命令")
    ap.add_argument("--weights", default="w.aicw", help="复现命令里的权重路径")
    ap.add_argument("--frames", help="帧清单（可选）：轻包复现要带原帧路径")
    ap.add_argument("--rules", help="规则集（可选）：从里面取模板路径，拼出能直接跑的命令")
    ap.add_argument("--exe", default="build/bin/aicam", help="复现命令里的可执行文件路径")
    args = ap.parse_args()

    ours = load_jsonl(args.ours)
    theirs = load_theirs(args.theirs)
    if not ours:
        raise SystemExit("%s 里没有判定记录" % args.ours)
    if not theirs:
        raise SystemExit("%s 里没有对方结论" % args.theirs)

    per_rule = any(t.get("rule_id") for t in theirs)
    tmap = read_rule_templates(args.rules) if args.rules else {}
    frames = read_frames(args.frames) if args.frames else {}

    # 我们的记录是"帧×条款"，第三方多数只给"帧"一个结论。按帧对账时必须先按口径聚合：
    # 任一条款 NG 即整帧 NG，否则任一 HOLD 即 HOLD，全 OK 才 OK（与 --rules/--batch 一致）。
    # 不聚合直接按帧配对会报"同一帧出现多次"，逼得人手工挑一条——那一步就会挑错。
    ours_by = {}
    for r in ours:
        k = key_of(r, per_rule)
        v = norm_verdict(r.get("verdict"))
        if not per_rule:
            cur = ours_by.get(k)
            if cur is None:
                ours_by[k] = {"rec": r, "verdict": v, "rules": 1,
                              "clauses": [r.get("clause", "-")]}
            else:
                cur["rules"] += 1
                cl = r.get("clause", "-")
                if cl not in cur["clauses"]:
                    cur["clauses"].append(cl)
                if v == "NG":
                    cur["verdict"] = "NG"
                    cur["rec"] = r          # 分歧行要能指出"是哪条条款让整帧不过"
                elif v == "HOLD" and cur["verdict"] != "NG":
                    cur["verdict"] = "HOLD"
                    if cur["rec"].get("verdict") != "HOLD":
                        cur["rec"] = r
            continue
        if k in ours_by:
            # 同一帧同一条款出现两条记录：宁可报错也不"后写覆盖"，那会把真分歧悄悄吞掉
            raise SystemExit("我们的记录里 %s 出现多次（%s）" % (k[0], k[1] or "-"))
        ours_by[k] = {"rec": r, "verdict": v, "rules": 1,
                      "clauses": [r.get("clause", "-")]}

    theirs_by = {}
    for t in theirs:
        k = key_of(t, per_rule)
        if k in theirs_by:
            raise SystemExit("对方结论里 %s 出现多次（%s）" % (k[0], k[1] or "-"))
        theirs_by[k] = t

    diffs = []
    same = 0
    for k, o in ours_by.items():
        t = theirs_by.get(k)
        if t is None:
            continue
        ov = o["verdict"]
        tv = norm_verdict(t.get("verdict"))
        if ov == tv:
            same += 1
        else:
            diffs.append((k, o, ov, tv))

    ours_only = sorted(set(ours_by) - set(theirs_by))
    theirs_only = sorted(set(theirs_by) - set(ours_by))
    common = len(ours_by) - len(ours_only)
    total_cmp = same + len(diffs)
    rate = (len(diffs) / total_cmp * 100.0) if total_cmp else 0.0

    L = []
    L.append("# %s" % args.title)
    L.append("")
    L.append("- 我们的记录：%d 条（`%s`）" % (len(ours), args.ours))
    L.append("- 对方结论：%d 条（`%s`），按%s配对" % (len(theirs), args.theirs,
                                              "帧×条款" if per_rule else "帧"))
    L.append("- 可比条目：%d，一致 %d，分歧 **%d**，分歧率 **%.1f%%**"
             % (total_cmp, same, len(diffs), rate))
    L.append("- 只有我们有记录：%d 条；只有对方有结论：%d 条（未参与分歧率）"
             % (len(ours_only), len(theirs_only)))
    L.append("")

    if diffs:
        L.append("## 分歧清单")
        L.append("")
        if args.packs:
            L.append("| # | 帧 | 条款 | 我们 | 对方 | 我们量值 | 阈值 | 类型 | 证据包 / 复现 |")
            L.append("|---|---|---|---|---|---|---|---|---|")
        else:
            L.append("| # | 帧 | 条款 | 我们 | 对方 | 我们量值 | 阈值 | 类型 |")
            L.append("|---|---|---|---|---|---|---|---|")
        missing_pack = 0
        for i, (k, o, ov, tv) in enumerate(diffs, 1):
            cells = ["%d" % i, "`%s`" % k[0], _clause_text(o), ov, tv,
                     fmt(o["rec"].get("measured")), fmt(o["rec"].get("limit")),
                     _kind(ov, tv)]
            if args.packs:
                p = find_pack(args.packs, k[0], o["rec"].get("rule_id", k[1]))
                if p is None:
                    missing_pack += 1
                    cells.append("**缺包**")
                else:
                    tmpl = tmap.get(o["rec"].get("rule_id", k[1]), "<模板>")
                    cmd = "%s --replay %s %s %s" % (args.exe, p, args.weights, tmpl)
                    # 轻包不存原帧：清单里有这一帧就把路径带上，否则命令只能返回 rc=32
                    fr = frames.get(k[0])
                    if fr:
                        cmd += " " + fr
                    cells.append("`%s`" % cmd)
            L.append("| %s |" % " | ".join(cells))
        L.append("")
        if args.packs and missing_pack:
            # 少了包的分歧行等于"只有结论、没有证据"：开头点明，不让人翻到最后才发现
            L.append("**%d 条分歧没有对应证据包**：这些条目只能看到结论，无法逐项复核。"
                     % missing_pack)
            L.append("")
    else:
        L.append("## 分歧清单")
        L.append("")
        L.append("无：可比条目结论完全一致。")
        L.append("")

    if ours_only or theirs_only:
        L.append("## 缺记录（未参与分歧率）")
        L.append("")
        if ours_only:
            L.append("只有我们有记录（对方未给结论，**不等于对方判 OK**）：")
            L.append("")
            for k in ours_only[:50]:
                L.append("- `%s` %s" % (k[0], k[1] or "-"))
            if len(ours_only) > 50:
                L.append("- ……共 %d 条" % len(ours_only))
            L.append("")
        if theirs_only:
            L.append("只有对方有结论（我们没跑到这一帧，覆盖率要单独说明）：")
            L.append("")
            for k in theirs_only[:50]:
                L.append("- `%s` %s" % (k[0], k[1] or "-"))
            if len(theirs_only) > 50:
                L.append("- ……共 %d 条" % len(theirs_only))
            L.append("")

    text = "\n".join(L) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text)
    else:
        sys.stdout.write(text)

    if args.csv_out:
        with open(args.csv_out, "w", encoding="utf-8", newline="") as f:
            w = csv.writer(f)
            w.writerow(["frame_id", "rule_id", "clause", "ours", "theirs",
                        "measured", "limit", "kind"])
            for k, o, ov, tv in diffs:
                w.writerow([k[0], k[1], _clause_text(o), ov, tv,
                            fmt(o["rec"].get("measured")), fmt(o["rec"].get("limit")),
                            _kind(ov, tv)])

    return 2 if (diffs or ours_only or theirs_only) else 0


def _clause_text(view):
    cl = view["clauses"]
    if view["rules"] > 1:
        # 多条条款聚合成整帧结论时，先写"让整帧不过的那一条"：评审第一眼要看的就是它
        return "%s 等 %d 条条款" % (view["rec"].get("clause", cl[0]), view["rules"])
    return cl[0] if cl else "-"


def _kind(ov, tv):
    if ov == "NG" and tv == "OK":
        return "我们 NG / 对方 OK"
    if ov == "OK" and tv == "NG":
        return "我们 OK / 对方 NG"
    if "HOLD" in (ov, tv):
        return "含 HOLD（依据不足）"
    return "%s / %s" % (ov, tv)


if __name__ == "__main__":
    sys.exit(main())
