"""自测：合成一份 CLIP 命名的 safetensors → 转换 → 读回，验证映射不丢、不错、不换序。

为什么能在没有真实权重时测：映射的正确性是结构问题（名字对不对、转置/拼接方向对不对），
与数值大小无关。q/k/v 三份刻意填成互不相同的常数，顺序错了立刻能看出来。

同时用 numpy 把"原始 CLIP 命名"与"容器命名"各自跑一遍前向，两条结果必须相同——
这比逐数组比对更能抓住"形状对了但语义换了轴"的错误。
"""
import os
import struct
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
sys.path.insert(0, HERE)

import clip_to_aicw  # noqa: E402
import aicw_pack  # noqa: E402

D, P, LAYERS, MLP, HEADS = 4, 2, 2, 8, 2
G = 2                 # 2x2 patch → 4 token
SEQ = G * G + 1
IMG = G * P

rng = np.random.RandomState(7)   # 固定种子，失败可复现


def save_safetensors(path, tensors, dtype="F32"):
    header = {}
    data = bytearray()
    np_dt = np.float32 if dtype == "F32" else np.float16
    for name, arr in tensors.items():
        a = np.ascontiguousarray(arr, dtype=np_dt)
        b = len(data)
        data += a.tobytes()
        header[name] = {"dtype": dtype, "shape": list(a.shape), "data_offsets": [b, len(data)]}
    head = json.dumps(header).encode("utf-8") if False else None
    import json as _json
    head = _json.dumps(header).encode("utf-8")
    with open(path, "wb") as f:
        f.write(struct.pack("<Q", len(head)))
        f.write(head)
        f.write(bytes(data))


sd = {}
e = "vision_model.embeddings."
sd[e + "class_embedding"] = rng.randn(D).astype(np.float32)
sd[e + "patch_embedding.weight"] = rng.randn(D, 3, P, P).astype(np.float32)
sd[e + "position_embedding.weight"] = rng.randn(SEQ, D).astype(np.float32)
sd["vision_model.pre_layrnorm.weight"] = (1 + 0.1 * rng.randn(D)).astype(np.float32)
sd["vision_model.pre_layrnorm.bias"] = (0.1 * rng.randn(D)).astype(np.float32)
sd["vision_model.post_layernorm.weight"] = (1 + 0.1 * rng.randn(D)).astype(np.float32)
sd["vision_model.post_layernorm.bias"] = (0.1 * rng.randn(D)).astype(np.float32)

for i in range(LAYERS):
    b = "vision_model.encoder.layers.%d." % i
    # q/k/v 用互不相同的常数，顺序错了结果会明显不同
    sd[b + "self_attn.q_proj.weight"] = np.full((D, D), 0.10, np.float32)
    sd[b + "self_attn.k_proj.weight"] = np.full((D, D), 0.20, np.float32)
    sd[b + "self_attn.v_proj.weight"] = np.full((D, D), 0.30, np.float32)
    sd[b + "self_attn.q_proj.bias"] = np.full(D, 0.01, np.float32)
    sd[b + "self_attn.k_proj.bias"] = np.full(D, 0.02, np.float32)
    sd[b + "self_attn.v_proj.bias"] = np.full(D, 0.03, np.float32)
    sd[b + "self_attn.out_proj.weight"] = (0.1 * rng.randn(D, D)).astype(np.float32)
    sd[b + "self_attn.out_proj.bias"] = (0.01 * rng.randn(D)).astype(np.float32)
    sd[b + "layer_norm1.weight"] = (1 + 0.05 * rng.randn(D)).astype(np.float32)
    sd[b + "layer_norm1.bias"] = (0.05 * rng.randn(D)).astype(np.float32)
    sd[b + "layer_norm2.weight"] = (1 + 0.05 * rng.randn(D)).astype(np.float32)
    sd[b + "layer_norm2.bias"] = (0.05 * rng.randn(D)).astype(np.float32)
    sd[b + "mlp.fc1.weight"] = (0.1 * rng.randn(MLP, D)).astype(np.float32)
    sd[b + "mlp.fc1.bias"] = (0.01 * rng.randn(MLP)).astype(np.float32)
    sd[b + "mlp.fc2.weight"] = (0.1 * rng.randn(D, MLP)).astype(np.float32)
    sd[b + "mlp.fc2.bias"] = (0.01 * rng.randn(D)).astype(np.float32)

st_path = os.path.join(HERE, "clip_tiny.safetensors")
AICW = os.path.join(HERE, "..", "data", "clip_tiny.aicw")
save_safetensors(st_path, sd)

size, entries = clip_to_aicw.convert(st_path, AICW, heads=HEADS)
back = aicw_pack.read_aicw(AICW)

# 1) 结构：条目数 = 8 顶层 + 12×层数 + 1 config
assert len(back) == 8 + 12 * LAYERS + 1, len(back)

# 2) QKV 拼接顺序：前 D 行必须是 q，中 D 行 k，后 D 行 v
qkv = back["blocks.0.qkv.weight"]
assert np.allclose(qkv[:D], 0.10) and np.allclose(qkv[D:2 * D], 0.20) \
    and np.allclose(qkv[2 * D:], 0.30), "QKV 顺序不是 q,k,v"
qkvb = back["blocks.0.qkv.bias"]
assert np.allclose(qkvb[:D], 0.01) and np.allclose(qkvb[D:2 * D], 0.02) \
    and np.allclose(qkvb[2 * D:], 0.03)

# 3) patch 权重展平方向：与 [d,3,P,P] 的 C-order 展平一致
assert back["patch.weight"].shape == (D, 3 * P * P)
assert np.array_equal(back["patch.weight"], sd["vision_model.embeddings.patch_embedding.weight"]
                      .reshape(D, -1))

# 4) config 与显式参数一致
cfg = back["config"]
assert tuple(cfg[:7].astype(int)) == (P, D, HEADS, MLP, LAYERS, IMG, IMG)

# 5) 语义：用两套命名各跑一遍 numpy 前向，结果必须逐位（近似到 f32）相同
def ln(a, w, b, eps=1e-5):
    mu = a.mean(axis=-1, keepdims=True)
    var = a.var(axis=-1, keepdims=True)
    return (a - mu) / np.sqrt(var + eps) * w + b


def gelu(a):
    return a * (1.0 / (1.0 + np.exp(-1.702 * a)))


img = rng.randn(3, IMG, IMG).astype(np.float32)


def forward(get, heads=HEADS):
    pw = get("patch.weight")
    d = pw.shape[0]
    patches = pw.reshape(d, -1) @ img.reshape(3, -1) if False else None
    # patch embed：[d][token]
    gh = IMG // P
    pt = np.zeros((d, gh * gh), np.float32)
    for py in range(gh):
        for px in range(gh):
            blk = img[:, py * P:(py + 1) * P, px * P:(px + 1) * P].reshape(-1)
            pt[:, py * gh + px] = pw @ blk + get("patch.bias")
    x = np.zeros((gh * gh + 1, d), np.float32)
    x[0] = get("cls") + get("pos")[0]
    for r in range(gh * gh):
        x[r + 1] = pt[:, r] + get("pos")[r + 1]
    x = np.stack([ln(x[i], get("ln_pre.weight"), get("ln_pre.bias")) for i in range(len(x))])
    for L in range(LAYERS):
        n1 = np.stack([ln(x[i], get("blocks.%d.ln1.weight" % L),
                          get("blocks.%d.ln1.bias" % L)) for i in range(len(x))])
        qkv = n1 @ get("blocks.%d.qkv.weight" % L).T + get("blocks.%d.qkv.bias" % L)
        q, k, v = qkv[:, :d], qkv[:, d:2 * d], qkv[:, 2 * d:]
        hd = d // heads
        att = np.zeros((len(x), d), np.float32)
        for h in range(heads):
            qh, kh, vh = q[:, h * hd:(h + 1) * hd], k[:, h * hd:(h + 1) * hd], v[:, h * hd:(h + 1) * hd]
            s = qh @ kh.T / np.sqrt(hd)
            s -= s.max(axis=-1, keepdims=True)
            ee = np.exp(s)
            att[:, h * hd:(h + 1) * hd] = (ee / ee.sum(axis=-1, keepdims=True)) @ vh
        h1 = x + (att @ get("blocks.%d.proj.weight" % L).T + get("blocks.%d.proj.bias" % L))
        n2 = np.stack([ln(h1[i], get("blocks.%d.ln2.weight" % L),
                          get("blocks.%d.ln2.bias" % L)) for i in range(len(x))])
        hid = gelu(n2 @ get("blocks.%d.fc1.weight" % L).T + get("blocks.%d.fc1.bias" % L))
        x = h1 + (hid @ get("blocks.%d.fc2.weight" % L).T + get("blocks.%d.fc2.bias" % L))
    return ln(x[0], get("ln_post.weight"), get("ln_post.bias"))


# 原始命名一侧：现场拼出同一套 canonical 视图（不做任何转置假设之外的事）
def orig_get(name):
    if name == "cls":
        return sd[e + "class_embedding"]
    if name == "patch.weight":
        return sd[e + "patch_embedding.weight"].reshape(D, -1)
    if name == "patch.bias":
        return np.zeros(D, np.float32)
    if name == "pos":
        return sd[e + "position_embedding.weight"]
    if name.startswith("ln_pre"):
        return sd["vision_model.pre_layrnorm." + name.split(".")[1]]
    if name.startswith("ln_post"):
        return sd["vision_model.post_layernorm." + name.split(".")[1]]
    p = name.split(".")
    L, leaf, kind = p[1], p[2], p[3]
    base = "vision_model.encoder.layers.%s." % L
    if leaf == "qkv":
        out = np.concatenate([sd[base + "self_attn.%s_proj.%s" % (p, kind)] for p in "qkv"], 0)
        return out
    if leaf == "proj":
        return sd[base + "self_attn.out_proj." + kind]
    if leaf in ("ln1", "ln2"):
        return sd[base + "layer_norm%s.%s" % (leaf[-1], kind)]
    if leaf == "fc1":
        return sd[base + "mlp.fc1." + kind]
    if leaf == "fc2":
        return sd[base + "mlp.fc2." + kind]
    raise KeyError(name)


a = forward(orig_get)
b = forward(lambda n: back[n].astype(np.float32))
diff = np.abs(a - b).max()
assert diff < 1e-6, "两套命名前向不一致: %g" % diff
print("selftest ok: entries=%d, forward max|diff|=%.2e" % (len(back), diff))
print("aicw bytes:", size)

# 给 C 侧留一份参考：用与 test_vit 相同的确定性输入，跑转换后的容器权重
det = ((((np.arange(3 * IMG * IMG) * 13) % 11) - 5) * 0.1).astype(np.float32).reshape(3, IMG, IMG)
img = det
ref = forward(lambda n: back[n].astype(np.float32))
print("expect_pooled = { " + ", ".join("%.9gf" % float(v) for v in ref) + " }")
