# 生成整塔（patch embed + CLS + 位置编码 + pre-LN + 2 层 block + post-LN）的数值参考
# 顺序按 CLIP ViT：patch → [CLS] 在首位 → 加 pos → pre-LN → blocks → post-LN → 取 CLS
import numpy as np

H = W = 4
P = 2
GH = GW = H // P
TOK = GH * GW
SEQ = TOK + 1
D, HEADS, MLP, LAYERS = 4, 2, 8, 2
EPS = 1e-5

def wgen(n, off=0):
    return ((((np.arange(n) + off) * 37) % 17) - 8).astype(np.float64) * 0.01

img = ((((np.arange(3 * H * W) * 13) % 11) - 5).astype(np.float64) * 0.1).reshape(3, H, W)

patch_w = wgen(D * 3 * P * P, 1).reshape(D, 3 * P * P)
patch_b = wgen(D, 3)
cls = wgen(D, 5)
pos = wgen(SEQ * D, 7).reshape(SEQ, D)
lnp_w, lnp_b = wgen(D, 9) + 1.0, wgen(D, 11)
lno_w, lno_b = wgen(D, 13) + 1.0, wgen(D, 15)

blocks = []
for L in range(LAYERS):
    off = 20 + L * 37
    blocks.append(dict(
        ln1_w=wgen(D, off) + 1.0, ln1_b=wgen(D, off + 2),
        ln2_w=wgen(D, off + 4) + 1.0, ln2_b=wgen(D, off + 6),
        qkv_w=wgen(3 * D * D, off + 8), qkv_b=wgen(3 * D, off + 10),
        proj_w=wgen(D * D, off + 12), proj_b=wgen(D, off + 14),
        fc1_w=wgen(MLP * D, off + 16), fc1_b=wgen(MLP, off + 18),
        fc2_w=wgen(D * MLP, off + 20), fc2_b=wgen(D, off + 22),
    ))

def ln(a, w, b):
    mu = a.mean(axis=-1, keepdims=True)
    var = a.var(axis=-1, keepdims=True)
    return (a - mu) / np.sqrt(var + EPS) * w + b

def quick_gelu(a):
    return a * (1.0 / (1.0 + np.exp(-1.702 * a)))

def block(x, p):
    n1 = ln(x, p["ln1_w"], p["ln1_b"])
    qkv = n1 @ p["qkv_w"].reshape(3 * D, D).T + p["qkv_b"]
    q, k, v = qkv[:, :D], qkv[:, D:2 * D], qkv[:, 2 * D:]
    hd = D // HEADS
    attn = np.zeros((SEQ, D))
    for h in range(HEADS):
        qh, kh, vh = q[:, h * hd:(h + 1) * hd], k[:, h * hd:(h + 1) * hd], v[:, h * hd:(h + 1) * hd]
        s = qh @ kh.T / np.sqrt(hd)
        s -= s.max(axis=-1, keepdims=True)
        e = np.exp(s)
        attn[:, h * hd:(h + 1) * hd] = (e / e.sum(axis=-1, keepdims=True)) @ vh
    h1 = x + (attn @ p["proj_w"].reshape(D, D).T + p["proj_b"])
    n2 = ln(h1, p["ln2_w"], p["ln2_b"])
    hid = quick_gelu(n2 @ p["fc1_w"].reshape(MLP, D).T + p["fc1_b"])
    return h1 + (hid @ p["fc2_w"].reshape(D, MLP).T + p["fc2_b"])

# patch embed：[d][gh][gw]
patches = np.zeros((D, TOK))
for py in range(GH):
    for px in range(GW):
        r = py * GW + px
        blk = img[:, py * P:(py + 1) * P, px * P:(px + 1) * P].reshape(-1)   # c*P*P + dy*P + dx
        patches[:, r] = patch_w @ blk + patch_b

x = np.zeros((SEQ, D))
x[0] = cls + pos[0]
for r in range(TOK):
    x[r + 1] = patches[:, r] + pos[r + 1]
x_pre = x.copy()
x = np.vstack([ln(x[i], lnp_w, lnp_b) for i in range(SEQ)])
for p in blocks:
    x = block(x, p)
pooled = ln(x[0], lno_w, lno_b)

def cf32(a):
    v = np.asarray(a, dtype=np.float32).ravel()
    return ", ".join((f"{float(t):.9g}" + ("" if ("." in f"{float(t):.9g}" or "e" in f"{float(t):.9g}") else ".0")) + "f" for t in v)

print("INPUT = {" + cf32(img) + "};")
print("PATCH_W = {" + cf32(patch_w) + "};")
print("PATCH_B = {" + cf32(patch_b) + "};")
print("CLS = {" + cf32(cls) + "};")
print("POS = {" + cf32(pos) + "};")
print("LNP_W = {" + cf32(lnp_w) + "};")
print("LNP_B = {" + cf32(lnp_b) + "};")
print("LNO_W = {" + cf32(lno_w) + "};")
print("LNO_B = {" + cf32(lno_b) + "};")
for i, p in enumerate(blocks):
    for key in ("ln1_w", "ln1_b", "ln2_w", "ln2_b", "qkv_w", "qkv_b", "proj_w", "proj_b",
                "fc1_w", "fc1_b", "fc2_w", "fc2_b"):
        print(f"L{i}_{key.upper()} = {{" + cf32(p[key]) + "};")
print("EXPECT_PATCHES = {" + cf32(patches) + "};")
print("EXPECT_POOLED = {" + cf32(pooled) + "};")
