#!/usr/bin/env python3
"""tools/scenario_init.py —— 场景脚手架：把"场景未定"变成"三份模板齐备，选定后填条款"

为什么要有这一步：P0-01 场景三选一还没拍板，但三套模板的骨架可以先搭好——
等客户选定再从头写规则集、配额表、字段映射，等于把两天的活压到一天。
这里按三个候选场景各生成一套骨架，**全部标成待填**：条款号、阈值、样本配额都留空位，
不假装已经知道答案。

生成的每套包含：
  rules.tpl      规则集模板（每行末尾标 <待填>，填完即可被 --rules 读）
  quota.md       样本配额表（四类样本 × 数量/来源/负责人）
  field_map.json 字段映射骨架（把本场景的记录字段对上客户台账字段）
  README.md      这一套怎么填、找谁要什么

另有 --demo：用演示值把模板填成可跑规则集，只用于验证"填完就能跑"，不产出业务结论。

用法：
  tools/scenario_init.py --scene ocr --out etc/scenes/ocr
  tools/scenario_init.py --scene ocr --out /tmp/s --demo

退出码：0 生成成功；2 参数不成立。
"""
import argparse
import json
import os
import sys

SCENES = {
    "ocr": {
        "name": "OCR 字符核对",
        "why": "样本最易获取、条款最易成文；同一张图里多行字符可用候选框逐行判。",
        "clauses": ["4.1.1", "4.1.2"],
        "rule_hint": "字符区比对：一处用余弦看方向是否一致，一处用 L2 看绝对偏移是否超限",
        "fields": [("frame_id", "图片编号"), ("verdict", "判定结论"),
                   ("clause", "标准条款"), ("measured", "实测值"),
                   ("limit", "标准阈值")],
        "quota": [("合格字符区", 60, "客户提供，含多字体/多字号"),
                  ("临界字符区", 40, "客户提供或现场采集，接近阈值"),
                  ("不合格字符区", 40, "客户历史判例"),
                  ("异常帧", 20, "模糊/过曝/缺角，验证降级通路")],
    },
    "assembly": {
        "name": "装配核对",
        "why": "一帧多工位，候选框天然对应“每个待核对零件”，逐框出结论。",
        "clauses": ["5.2.1", "5.2.2"],
        "rule_hint": "零件在位与朝向：余弦看模板相似，L2 看在位偏移",
        "fields": [("frame_id", "工位图编号"), ("verdict", "判定结论"),
                   ("clause", "作业标准条款"), ("measured", "实测相似度/偏移"),
                   ("limit", "标准阈值")],
        "quota": [("在位合格", 60, "客户正常产线图"), ("缺件", 30, "客户历史 NG 判例"),
                  ("错位/装反", 30, "客户历史 NG 判例"), ("遮挡/反光", 20, "现场采集")],
    },
    "color": {
        "name": "颜色一致性",
        "why": "同一工件在不同光照下比对，重点在采集条件固定与阈值可复述。",
        "clauses": ["6.3.1", "6.3.2"],
        "rule_hint": "色差：余弦看色相方向，L2 看绝对色差",
        "fields": [("frame_id", "样品图编号"), ("verdict", "判定结论"),
                   ("clause", "色差标准条款"), ("measured", "色差量值"),
                   ("limit", "标准阈值")],
        "quota": [("合格色", 60, "客户标准样"), ("临界色", 40, "客户边界样"),
                  ("不合格色", 40, "客户历史 NG 样"), ("光照异常", 20, "现场采集")],
    },
}


def write_rules(path, sc, demo, weights_name):
    lines = ["# aicam.rules/1 —— %s（场景脚手架，生成后请逐行填 <待填>）" % sc["name"], ""]
    lines.append("standard %s" % ("演示标准（仅验机制，不可引用）" if demo
                                     else "<待填：客户标准全名与编号>"))
    lines.append("")
    for i, cl in enumerate(sc["clauses"]):
        metric = "cosine" if i == 0 else "l2"
        limit = "0.900000" if demo and metric == "cosine" else ("0.002000" if demo else "<待填阈值>")
        hint = sc["rule_hint"]
        if "：" in hint:
            hint = hint.split("：", 1)[1]
        lines.append("# %s：%s（%s）" % (cl, metric, hint))
        lines.append("R-%s-%s  %s %s  %s  %s%s"
                     % (cl.replace(".", "-"), "a" if i == 0 else "b",
                        metric, limit, weights_name, cl,
                        "" if demo else "   # <待填：确认度量与阈值>"))
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")


def write_quota(path, sc):
    lines = ["# %s　样本配额表（P0-04）" % sc["name"], "",
             "四类样本缺一不可：只有合格样本，测不出漏判；只有不合格样本，测不出误判。", "",
             "| 类别 | 数量 | 来源 | 负责人 | 状态 |", "| --- | --- | --- | --- | --- |"]
    for cat, n, src in sc["quota"]:
        lines.append("| %s | %d | %s | <待填> | 未到 |" % (cat, n, src))
    lines += ["", "合计 %d 张。到齐后在《样本到位记录》上签字，再启动 P0-04 校验。" % sum(q[1] for q in sc["quota"])]
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")


def write_field_map(path, sc):
    mapping = {
        "schema": "aicam.field-map/1",
        "scene": sc["name"],
        "note": "左列是本系统的记录字段，右列<待填>客户台账字段名；只改名不改数。",
        "map": [{"from": f, "to": "<待填：%s>" % desc} for f, desc in sc["fields"]],
    }
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(mapping, fh, ensure_ascii=False, indent=2)
        fh.write("\n")


def write_readme(path, sc):
    lines = ["# %s（场景脚手架）" % sc["name"], "",
             "适用判断：%s" % sc["why"], "",
             "## 要填的三处", "",
             "1. `rules.tpl`：标准全名、每条条款的度量与阈值（阈值必须来自客户标准，不能沿用演示值）；",
             "2. `quota.md`：四类样本的来源与负责人；",
             "3. `field_map.json`：右侧客户台账字段名。", "",
             "## 填完之后", "",
             "```bash",
             "cp rules.tpl rules.txt   # 去掉后缀 <待填> 后即可被 --rules 读取",
             "make check && make regress",
             "```", "",
             "阈值未定时不要跑对外报告：演示值只用于验证机制，不能作为结论引用。"]
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--scene", required=True, choices=sorted(SCENES))
    ap.add_argument("--out", required=True)
    ap.add_argument("--demo", action="store_true", help="用演示值填成可跑规则集（仅验证机制）")
    ap.add_argument("--weights", default="clip_tiny_template.aicw")
    a = ap.parse_args(argv)

    sc = SCENES[a.scene]
    os.makedirs(a.out, exist_ok=True)
    rules_name = "rules.txt" if a.demo else "rules.tpl"
    write_rules(os.path.join(a.out, rules_name), sc, a.demo, a.weights)
    write_quota(os.path.join(a.out, "quota.md"), sc)
    write_field_map(os.path.join(a.out, "field_map.json"), sc)
    write_readme(os.path.join(a.out, "README.md"), sc)
    print("scenario-init: %s（%s，%s）" % (a.out, sc["name"],
                                          "演示值，仅验机制" if a.demo else "待填模板"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
