# 生成视觉塔 block 的数值参考（float64 计算，落成 f32 常量）
# 与 C 端口径一致：LN 用总体方差、softmax 减最大值、quick-GELU = x*sigmoid(1.702x)
import numpy as np

SEQ, D, H, M = 3, 4, 2, 8
EPS = 1e-5

def wgen(n):
    return (((np.arange(n) * 37) % 17) - 8).astype(np.float64) * 0.01

x = ((((np.arange(SEQ * D) * 13) % 11) - 5).astype(np.float64) * 0.1).reshape(SEQ, D)

ln1_w, ln1_b = wgen(D) + 1.0, wgen(D)
ln2_w, ln2_b = wgen(D) + 1.0, wgen(D)
qkv_w = wgen(3 * D * D).reshape(3 * D, D)
qkv_b = wgen(3 * D)
proj_w = wgen(D * D).reshape(D, D)
proj_b = wgen(D)
fc1_w = wgen(M * D).reshape(M, D)
fc1_b = wgen(M)
fc2_w = wgen(D * M).reshape(D, M)
fc2_b = wgen(D)

def ln(a, w, b):
    mu = a.mean(axis=-1, keepdims=True)
    var = a.var(axis=-1, keepdims=True)
    return (a - mu) / np.sqrt(var + EPS) * w + b

def quick_gelu(a):
    return a * (1.0 / (1.0 + np.exp(-1.702 * a)))

def block(x):
    n1 = ln(x, ln1_w, ln1_b)
    qkv = n1 @ qkv_w.T + qkv_b
    q, k, v = qkv[:, :D], qkv[:, D:2 * D], qkv[:, 2 * D:]
    hd = D // H
    scale = 1.0 / np.sqrt(hd)
    attn = np.zeros((SEQ, D))
    for h in range(H):
        qh = q[:, h * hd:(h + 1) * hd]
        kh = k[:, h * hd:(h + 1) * hd]
        vh = v[:, h * hd:(h + 1) * hd]
        s = qh @ kh.T * scale
        s = s - s.max(axis=-1, keepdims=True)
        e = np.exp(s)
        p = e / e.sum(axis=-1, keepdims=True)
        attn[:, h * hd:(h + 1) * hd] = p @ vh
    h1 = x + (attn @ proj_w.T + proj_b)
    n2 = ln(h1, ln2_w, ln2_b)
    hid = quick_gelu(n2 @ fc1_w.T + fc1_b)
    return h1 + (hid @ fc2_w.T + fc2_b), {"ln1": n1, "attn": attn, "h1": h1}

y, inter = block(x)

def cf32(a):
    v = np.asarray(a, dtype=np.float32).ravel()
    return ", ".join((f"{float(t):.9g}" + ("" if ("." in f"{float(t):.9g}" or "e" in f"{float(t):.9g}") else ".0")) + "f" for t in v)

print("/* 由 numpy float64 计算，四舍五入到 f32 常量 */")
print("SEQ,D,H,M =", SEQ, D, H, M)
print("INPUT  = {" + cf32(x) + "};")
print("LN1_W  = {" + cf32(ln1_w) + "};")
print("LN1_B  = {" + cf32(ln1_b) + "};")
print("LN2_W  = {" + cf32(ln2_w) + "};")
print("LN2_B  = {" + cf32(ln2_b) + "};")
print("QKV_W  = {" + cf32(qkv_w) + "};")
print("QKV_B  = {" + cf32(qkv_b) + "};")
print("PROJ_W = {" + cf32(proj_w) + "};")
print("PROJ_B = {" + cf32(proj_b) + "};")
print("FC1_W  = {" + cf32(fc1_w) + "};")
print("FC1_B  = {" + cf32(fc1_b) + "};")
print("FC2_W  = {" + cf32(fc2_w) + "};")
print("FC2_B  = {" + cf32(fc2_b) + "};")
print("EXPECT = {" + cf32(y) + "};")
# 中间量也给出，便于定位是哪一层先偏
qkv_all = ln(x, ln1_w, ln1_b) @ qkv_w.T + qkv_b
print("EXPECT_LN1 = {" + cf32(ln(x, ln1_w, ln1_b)) + "};")
print("EXPECT_QKV = {" + cf32(qkv_all) + "};")
print("EXPECT_ATTN = {" + cf32(inter["attn"]) + "};")
print("EXPECT_H1 = {" + cf32(inter["h1"]) + "};")
