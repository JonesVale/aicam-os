"""生成 test/data/tower_small.aicw：与 gen_vit_golden.py 完全同一组权重的容器版本。

两份脚本刻意共用同一套确定性公式与偏移量，因此容器里的数值必须与 C 测试里那组
内联常量逐个相同——这样"容器加载路径"与"直传指针路径"跑出来必须是同一个 pooled。
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
sys.path.insert(0, HERE)

from aicw_pack import write_aicw, read_aicw  # noqa: E402

H = W = 4
P = 2
GH = GW = H // P
SEQ = GH * GW + 1
D, HEADS, MLP, LAYERS = 4, 2, 8, 2


def wgen(n, off=0):
    return ((((np.arange(n) + off) * 37) % 17) - 8).astype(np.float64) * 0.01


entries = []
entries.append(("config", np.array([P, D, HEADS, MLP, LAYERS, H, W, 1e-5], dtype=np.float64)))
entries.append(("patch.weight", wgen(D * 3 * P * P, 1).reshape(D, 3 * P * P)))
entries.append(("patch.bias", wgen(D, 3)))
entries.append(("cls", wgen(D, 5)))
entries.append(("pos", wgen(SEQ * D, 7).reshape(SEQ, D)))
entries.append(("ln_pre.weight", wgen(D, 9) + 1.0))
entries.append(("ln_pre.bias", wgen(D, 11)))
entries.append(("ln_post.weight", wgen(D, 13) + 1.0))
entries.append(("ln_post.bias", wgen(D, 15)))

for L in range(LAYERS):
    off = 20 + L * 37
    p = "blocks.%d." % L
    entries.append((p + "ln1.weight", wgen(D, off) + 1.0))
    entries.append((p + "ln1.bias", wgen(D, off + 2)))
    entries.append((p + "ln2.weight", wgen(D, off + 4) + 1.0))
    entries.append((p + "ln2.bias", wgen(D, off + 6)))
    entries.append((p + "qkv.weight", wgen(3 * D * D, off + 8).reshape(3 * D, D)))
    entries.append((p + "qkv.bias", wgen(3 * D, off + 10)))
    entries.append((p + "proj.weight", wgen(D * D, off + 12).reshape(D, D)))
    entries.append((p + "proj.bias", wgen(D, off + 14)))
    entries.append((p + "fc1.weight", wgen(MLP * D, off + 16).reshape(MLP, D)))
    entries.append((p + "fc1.bias", wgen(MLP, off + 18)))
    entries.append((p + "fc2.weight", wgen(D * MLP, off + 20).reshape(D, MLP)))
    entries.append((p + "fc2.bias", wgen(D, off + 22)))

entries = [(n, a.astype(np.float32)) for n, a in entries]
out = os.path.join(HERE, "..", "data", "tower_small.aicw")
size = write_aicw(out, entries)
print("wrote", out, size, "bytes,", len(entries), "entries")

# 自读一遍，确认写进去的能原样读回
back = read_aicw(out)
for n, a in entries:
    assert np.array_equal(back[n], a), n
print("roundtrip ok")
