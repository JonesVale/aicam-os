#!/usr/bin/env bash
# tools/check_purity.sh —— 把三条硬纪律从"文档里的承诺"变成"能失败的门禁"
#
# 纪律写在方案里不算数：只要有一次手滑，判定结果就变成"看运气"。这个脚本检查的是
# 代码树本身，不是文档：
#   1) 判定路径不读系统时间、不读环境变量、不读随机源；
#   2) 不为了跑分关掉浮点语义（-ffast-math / 允许 FMA 合并 / 自动向量化改写求和顺序）；
#   3) 指令集只在 kernel 目录开——别的目录一旦吃到 -mavx2，就会在不同机器上算出不同结果。
#
# 任何一条不满足就退出 1，直接卡住提交。
set -u
cd "$(dirname "$0")/.." || exit 9

fail=0
ok()  { printf '  [OK]   %s\n' "$1"; }
bad() { printf '  [FAIL] %s\n' "$1"; fail=$((fail + 1)); }

# ---------- 1) 判定路径的输入纯净性 ----------
# 只查"决定结论"的目录；host/clock.c 是专门的计时模块，允许它读时间（但它不进判定）。
DIRS="src/judge src/pipeline src/kernel src/evidence"
# 取时间、取环境、取随机、取进程身份，一律禁止。
# 前置条件写成"前一个字符不是标识符字符"，这样 `aicam_time_now(` 这类自有前缀不会误报，
# 而 `(void)getenv(`、`x = rand(` 这种真实调用一定命中。
BANNED='([^A-Za-z0-9_]|^)(time|gettimeofday|clock_gettime|localtime|gmtime|getenv|putenv|secu?rand|setenv|unsetenv|getpid|getuid|drand48|lrand48|rand|srand|random)[[:space:]]*[(]'
BANNED_PATH='/dev/urandom|/proc/sys'
hits=""
for d in $DIRS; do
  [ -d "$d" ] || continue
  # 先剔掉纯注释行（行首是 * 或 /* 的行），避免把"我们不用 time()"这类说明本身当成违规
  h=$(grep -rnE "$BANNED|$BANNED_PATH" --include='*.c' --include='*.h' "$d" 2>/dev/null \
      | grep -vE ':[[:space:]]*(/\*|\*)' || true)
  [ -n "$h" ] && hits="$hits$h
"
done
if [ -z "$hits" ]; then
  ok "判定路径（$DIRS）不读时间/环境/随机源"
else
  bad "判定路径出现禁止调用："
  printf '%s' "$hits" | sed 's/^/         /'
fi

# ---------- 2) 浮点语义 ----------
FLAGS=build/flags.mk
if grep -q -- '-ffast-math' "$FLAGS" Makefile 2>/dev/null; then
  bad "出现了 -ffast-math（它会重排求和、把 NaN 真值变成假设，判定结果不可复现）"
else
  ok "未使用 -ffast-math"
fi
for f in -ffp-contract=off -fno-tree-vectorize; do
  if grep -q -- "$f" "$FLAGS"; then
    ok "保留 $f"
  else
    bad "缺少 $f（浮点收缩或自动向量化会改变求和顺序，跨机器结果不再逐位一致）"
  fi
done
if grep -q -- '-march=native' "$FLAGS" Makefile 2>/dev/null; then
  bad "出现 -march=native（同一份二进制在不同 CPU 上会编译出不同指令序列，无法对拍）"
else
  ok "未使用 -march=native"
fi

# ---------- 3) 指令集只开在 kernel ----------
# 按规则块归属判断：CFLAGS_ISA 只允许出现在"目标里带 kernel/"的那条规则里。
# （不做简单的行内 grep：recipe 行本身往往不写目录，只看行会把正确写法误判成违规。）
isa_off=$(awk '
  /^\$\(OBJDIR\)\// && /:/ { target = $1 }
  /CFLAGS_ISA/ && !/CFLAGS_ISA[[:space:]]*[:+?]?=/ {
    if (target !~ /kernel\//) printf "  %s -> %s\n", target, $0
  }
' Makefile)
if [ -z "$isa_off" ]; then
  if grep -q 'CFLAGS_ISA' Makefile; then
    ok "CFLAGS_ISA 只作用于 kernel 目录"
  else
    bad "Makefile 里没有使用 CFLAGS_ISA 的地方（kernel 优化失效或被人删掉）"
  fi
else
  bad "CFLAGS_ISA 被用在了 kernel 之外："
  printf '%s\n' "$isa_off" | sed 's/^/         /'
fi
if grep -q -- '-mavx2' "$FLAGS"; then
  ok "kernel 走 AVX2 开关（CFLAGS_ISA）"
else
  bad "flags.mk 里找不到 -mavx2：要么 AVX2 路径没编译，要么纪律被改"
fi

echo
if [ "$fail" -eq 0 ]; then
  echo "purity: all green"
  exit 0
fi
echo "purity: $fail 项失败"
exit 1
