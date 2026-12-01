#!/usr/bin/env python3
"""tools/blind_check.py —— B-14 盲测记录核验（把"三名独立人员全部成功"变成可执行判据）

WBS 对 B-14 的判据只有一句：三名独立人员全部成功。这句话不落地，就会变成"我问过了，都说可以"。
这里把它拆成机器能查的四条：

  ① 人数与独立性：至少 3 个不同姓名，姓名互不相同（同名同姓的两个人只能算一人）；
  ② 每人都覆盖了全部包：replay.txt 里的"复现一致"行数 == 包目录里的 .evp 份数；
  ③ 每人都没出现差异：不得出现 `[差异]`、`[FAIL]`、`BAD`、`rc=30` 之类字样；
  ④ 每人的输出都以 `复现一致（9 项）` 收尾——项数写死，是为了防止"少比一项还显示一致"
     （历史上上限 8 而检查项 9，报告就少过一行）。

用法：
  python3 tools/blind_check.py --kit /tmp/kit --reports /tmp/reports

reports 目录结构（每人一个子目录）：
  reports/zhangsan/name.txt  reports/zhangsan/replay.txt
  reports/lisi/name.txt      reports/lisi/replay.txt
  reports/wangwu/name.txt    reports/wangwu/replay.txt

退出码：0 全部通过；2 有人失败或缺人；1 输入不成立（目录/参数问题）。
"""

import argparse
import os
import sys

OK_TAIL = "复现一致（9 项）"
BAD_MARKS = ("[差异]", "[FAIL]", "BAD ", "复现失败", "rc=30", "rc=31", "rc=32", "rc=33")


def pack_count(kit):
    p = os.path.join(kit, "packs")
    if not os.path.isdir(p):
        return -1
    return len([n for n in os.listdir(p) if n.endswith(".evp")])


def check_person(path, n_packs):
    name = ""
    nfp = os.path.join(path, "name.txt")
    if os.path.isfile(nfp):
        with open(nfp, encoding="utf-8") as f:
            name = f.read().strip()
    rfp = os.path.join(path, "replay.txt")
    if not os.path.isfile(rfp):
        return name, ["缺少 replay.txt"], 0
    with open(rfp, encoding="utf-8") as f:
        text = f.read()
    problems = []
    if not name:
        problems.append("name.txt 为空或缺失")
    if n_packs > 0 and text.count(OK_TAIL) != n_packs:
        problems.append("覆盖 %d/%d 份包（每份都要有一行 %s）"
                        % (text.count(OK_TAIL), n_packs, OK_TAIL))
    for mark in BAD_MARKS:
        if mark in text:
            problems.append("出现失败标记 %s" % mark.strip())
    if "复现一致" in text and OK_TAIL not in text:
        problems.append("逐项数不对（要求 %s）" % OK_TAIL)
    return name, problems, text.count(OK_TAIL)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kit", required=True, help="blind_kit.py 生成的材料包目录")
    ap.add_argument("--reports", required=True, help="三人交回的目录（每人一个子目录）")
    ap.add_argument("--need", type=int, default=3, help="至少几份独立记录（默认 3）")
    args = ap.parse_args()

    n_packs = pack_count(args.kit)
    if n_packs <= 0:
        print("材料包不成立：%s/packs 里没有 .evp" % args.kit, file=sys.stderr)
        return 1
    if not os.path.isdir(args.reports):
        print("交回目录不存在：%s" % args.reports, file=sys.stderr)
        return 1

    persons = sorted(d for d in os.listdir(args.reports)
                     if os.path.isdir(os.path.join(args.reports, d)))
    rows, names, bad = [], [], 0
    for d in persons:
        name, problems, covered = check_person(os.path.join(args.reports, d), n_packs)
        rows.append((d, name, covered, problems))
        if name:
            names.append(name)
        if problems:
            bad += 1

    print("材料包        : %s（%d 份包）" % (args.kit, n_packs))
    print("交回记录      : %d 份（要求 ≥ %d）" % (len(rows), args.need))
    print("独立姓名      : %d（%s）" % (len(set(names)), "、".join(sorted(set(names))) or "无"))
    for d, name, covered, problems in rows:
        if problems:
            print("  [FAIL] %-12s %-8s %s" % (d, name or "(未署名)", "；".join(problems)))
        else:
            print("  [OK]   %-12s %-8s 覆盖 %d/%d 份包，逐项一致" % (d, name, covered, n_packs))

    fail = []
    if len(rows) < args.need:
        fail.append("记录份数不足（%d < %d）" % (len(rows), args.need))
    if len(set(names)) < args.need:
        fail.append("独立姓名不足（%d < %d）——同名不能算两人" % (len(set(names)), args.need))
    if bad:
        fail.append("%d 份记录有失败或覆盖不全" % bad)

    if fail:
        print("结论          : 盲测未通过——" + "；".join(fail))
        return 2
    print("结论          : 盲测通过（%d 名独立人员，各覆盖 %d 份包，全部逐项一致）"
          % (len(set(names)), n_packs))
    return 0


if __name__ == "__main__":
    sys.exit(main())
