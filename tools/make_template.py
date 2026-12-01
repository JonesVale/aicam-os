"""tools/make_template.py —— 把一帧的特征向量冻结成模板容器（A-10 前置）

模板不是"调参调出来的数"，而是某一张已裁定合格的基准帧经同一条管线算出的特征，
原样存成 AICW 容器（一条名为 template 的 1 维 f32）。这样模板与权重、与判定记录
三者可以各自被校验，谁被动过都能立刻发现。

输入是 `aicam --features` 打印的 pooled 行（形如 `pooled[4]     : 1.819950 ...`），
或用 --values 直接给一串空格分隔的数。输出会顺带打印模板自身的 SHA-256，
写进证据包时拿它对齐。

用法:
    aicam --features w.aicw ref.jpg > feat.txt
    python tools/make_template.py feat.txt tmpl.aicw
    python tools/make_template.py --values "1.0 2.0 3.0" tmpl.aicw
"""

import argparse
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from aicw_pack import read_aicw, write_aicw  # noqa: E402

import numpy as np  # noqa: E402


def parse_features(text):
    """从 --features 输出里取 pooled 那一行的数值；找不到就报错，不猜。"""
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped.startswith("pooled"):
            continue
        _, sep, values = stripped.partition(":")
        if not sep:
            continue
        return [float(v) for v in values.split()]
    raise SystemExit("输入里没有 pooled 行（先用 aicam --features 生成）")


def main():
    ap = argparse.ArgumentParser(description="把特征向量冻结成模板容器")
    ap.add_argument("source", nargs="?", help="aicam --features 的输出文件；- 表示标准输入")
    ap.add_argument("out", help="输出的 .aicw 路径")
    ap.add_argument("--values", default=None, help="直接给空格分隔的数值，跳过文件解析")
    args = ap.parse_args()

    if args.values is not None:
        values = [float(v) for v in args.values.split()]
    else:
        if args.source is None:
            raise SystemExit("需要特征文件，或 --values")
        text = sys.stdin.read() if args.source == "-" else open(args.source, encoding="utf-8").read()
        values = parse_features(text)

    if not values:
        raise SystemExit("特征为空")
    # 至少 2 维：1 维的"方向的相似度"没有意义，允许它会让余弦度量静默退化成常数比较
    if len(values) < 2:
        raise SystemExit("特征维度 %d 太小（至少 2）" % len(values))

    entries = [("template", np.asarray(values, dtype=np.float32))]
    write_aicw(args.out, entries)
    # 写完立刻读回：容器要么能被自己读回来，要么就不该交给判定层
    back = read_aicw(args.out)["template"]
    if back.shape != (len(values),) or not np.array_equal(back, np.asarray(values, dtype=np.float32)):
        raise SystemExit("读回校验失败：容器内容与输入不一致")

    digest = hashlib.sha256()
    with open(args.out, "rb") as fh:
        digest.update(fh.read())
    print("template   : %d 维" % len(values))
    print("file       : %s (%d bytes)" % (args.out, os.path.getsize(args.out)))
    print("sha256     : %s" % digest.hexdigest())
    print("first/last : %g / %g" % (values[0], values[-1]))


if __name__ == "__main__":
    main()
