#!/usr/bin/env bash
# tools/check_platform.sh —— 运行平台的硬门槛（X-06 机器矩阵）
#
# 这台引擎跑在哪、不能跑在哪，必须在构建前说清楚，而不是等到客户机器上出现
# “Exec format error” 或“编译到一半报 avx2 未定义”。三条门槛：
#   1) 架构 x86-64（ARM 不在本期范围：kernel 目录的 AVX2 内联汇编没有对应实现）
#   2) 指令集 AVX2 + FMA + F16C（判定内核与 f16 权重都依赖）
#   3) glibc ≥ 2.28（构建用的符号版本，客户机只能比它新）
#
# 用法：
#   tools/check_platform.sh             # 人读输出，含一行适合贴进机器矩阵的摘要
#   tools/check_platform.sh --quiet     # 只在不满足时报错（构建前用）
#   tools/check_platform.sh --simulate-arch armv7l --simulate-flags "sse4_1"
#
# 退出码：0 满足；3 不满足；2 参数不成立。

set -u

QUIET=0
SIM_ARCH=""
SIM_FLAGS=""
MIN_GLIBC="2.28"

while [ $# -gt 0 ]; do
  case "$1" in
    --quiet) QUIET=1; shift ;;
    --simulate-arch) SIM_ARCH=${2:-}; shift 2 ;;
    --simulate-flags) SIM_FLAGS=${2:-}; shift 2 ;;
    -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
    *) echo "未知参数：$1" >&2; exit 2 ;;
  esac
done

ARCH=${SIM_ARCH:-$(uname -m)}
if [ -n "$SIM_FLAGS" ]; then
  FLAGS=$SIM_FLAGS
elif [ -r /proc/cpuinfo ]; then
  FLAGS=$(grep -m1 '^flags' /proc/cpuinfo 2>/dev/null | cut -d: -f2- || true)
else
  FLAGS=""
fi

GLIBC=$( (ldd --version 2>/dev/null || /lib/x86_64-linux-gnu/libc.so.6 2>/dev/null) | head -1 \
         | grep -oE '[0-9]+\.[0-9]+' | tail -1)
[ -n "${GLIBC:-}" ] || GLIBC="0.00"

ver_ge() {  # $1 >= $2 ?
  local a_major=${1%%.*} a_minor=${1#*.} b_major=${2%%.*} b_minor=${2#*.}
  [ "$a_major" -ge "$b_major" ] 2>/dev/null || return 1
  if [ "$a_major" -eq "$b_major" ]; then
    [ "$a_minor" -ge "$b_minor" ] 2>/dev/null || return 1
  fi
  return 0
}

REASONS=""
[ "$ARCH" = "x86_64" ] || REASONS="$REASONS 架构 $ARCH 不是 x86-64（ARM 不在本期范围）；"
for need in avx2 fma f16c; do
  case " $FLAGS " in
    *" $need "*) ;;
    *) REASONS="$REASONS CPU 缺 $need；" ;;
  esac
done
ver_ge "$GLIBC" "$MIN_GLIBC" || REASONS="$REASONS glibc $GLIBC 低于 $MIN_GLIBC；"

have_flags=$(printf '%s' "$FLAGS" | tr ' ' '\n' \
  | grep -E '^(avx2|fma|f16c|avx512f)$' | sort -u | tr '\n' ' ' | sed 's/ /+/g; s/+$//')

if [ -z "$REASONS" ]; then
  [ "$QUIET" -eq 1 ] || {
    printf '平台检查：通过\n'
    printf '  架构 %s ／ 指令集 %s ／ glibc %s\n' "$ARCH" "${have_flags:-未知}" "$GLIBC"
  }
  exit 0
fi

{
  printf 'platform: %s 不满足运行要求\n' "$ARCH"
  printf '  %s\n' "$REASONS"
  printf '  要求：x86-64 + AVX2/FMA/F16C + glibc >= %s\n' "$MIN_GLIBC"
} >&2
exit 3
