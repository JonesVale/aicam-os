#!/usr/bin/env bash
# tools/friday_ritual.sh —— 甲-4：把"每周五跑一遍、结果进台账"这件事变成一条命令
#
# 为什么要脚本化：靠人记得每周五执行，等于没有节律。台账的价值在于"连续"，
# 断一周就看不出漂移是从哪次改动开始的。
#
# 它只做四件事，全部是既有的、可复现的检查，不新增判定逻辑：
#   1. 平台门槛（客户机同款检查，先挡"构建机通过、客户机不通过"）
#   2. 构建 + 单测（0 警告是硬要求，这里同时把警告数打出来）
#   3. 全量回归，结果按次记入 回归台账.md
#   4. 版本台账重生成，并把相对上一次的差异点打出来
#
# 用法：tools/friday_ritual.sh [--note "本周关注点"] [--no-commit]
# 退出码：0 四项全过；1 有检查失败（台账照记，失败行留在日志里）
set -u

NOTE="每周节律"
DO_COMMIT=1
while [ $# -gt 0 ]; do
  case "$1" in
    --note) NOTE=${2:-}; shift 2 ;;
    --no-commit) DO_COMMIT=0; shift ;;
    *) printf 'friday-ritual: 未知参数 %s\n' "$1" >&2; exit 1 ;;
  esac
done

cd "$(dirname "$0")/.." || exit 1
STAMP=$(date +%Y%m%d-%H%M%S)
LOG=${TMPDIR:-/tmp}/ritual-$STAMP.log
FAIL=0

say() { printf '%s\n' "$*"; }
step() { printf '\n== %s ==\n' "$*" | tee -a "$LOG"; }

: >"$LOG"

step "1/4 平台门槛"
if bash tools/check_platform.sh >>"$LOG" 2>&1; then
  say "平台门槛：通过"
else
  say "平台门槛：不通过（详见 $LOG）"; FAIL=1
fi

step "2/4 构建与单测"
WARN=$(make 2>&1 | grep -cE 'warning:' || true)
if [ "${WARN:-0}" -ne 0 ]; then
  say "构建警告 $WARN 条：0 警告是硬要求"; FAIL=1
else
  say "构建：0 警告"
fi
if make check >>"$LOG" 2>&1; then
  say "单测：全绿"
else
  say "单测：失败（详见 $LOG）"; FAIL=1
fi

step "3/4 全量回归"
if bash tools/regress.sh >"$LOG.rg" 2>&1; then
  OK=$(grep -cF '[OK]' "$LOG.rg")
  say "回归：$OK 项全过"
  if python3 tools/regress_log.py --log "$LOG.rg" --ledger 回归台账.md --note "$NOTE" >>"$LOG" 2>&1; then
    say "台账：已记入 回归台账.md"
  else
    say "台账：记入失败（工具本身有问题，先修工具）"; FAIL=1
  fi
else
  OK=$(grep -cF '[OK]' "$LOG.rg")
  BAD=$(grep -cF '[FAIL]' "$LOG.rg")
  say "回归：$OK 项通过、$BAD 项失败"
  python3 tools/regress_log.py --log "$LOG.rg" --ledger 回归台账.md --note "$NOTE（有失败）" >>"$LOG" 2>&1 || true
  FAIL=1
fi

step "4/4 版本台账"
if make ledger >>"$LOG" 2>&1; then
  say "版本台账：已按当前提交重生成"
else
  say "版本台账：生成失败"; FAIL=1
fi

step "汇总"
say "日志：$LOG"
if [ "$DO_COMMIT" -eq 1 ] && [ "$FAIL" -eq 0 ]; then
  say "下一步：$NOTE 这次结果可以提交（git add 回归台账.md 版本台账.md）"
else
  say "下一步：先看日志再决定；有失败不要提交台账外的代码改动"
fi
[ "$FAIL" -eq 0 ] || exit 1
printf 'ritual: all green\n'
