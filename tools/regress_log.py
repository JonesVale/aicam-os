#!/usr/bin/env python3
# tools/regress_log.py —— 回归台账（X-02 差分台账 / X-01 节律的落地载体）
#
# 每次全回归的输出是过程，不是资产：日志留在 /tmp 里，下次一覆盖，“这项从哪天开始不过”
# 就再也答不出来。本工具把一次回归压成台账的一行：日期、提交、总项、通过、失败项。
#
# 用法：
#   bash tools/regress.sh > /tmp/rg.log 2>&1
#   python3 tools/regress_log.py --log /tmp/rg.log --note "X-06 平台门槛接入"
#   python3 tools/regress_log.py --log /tmp/rg.log --dry-run     # 只打印将要追加的行
#
# 退出码：0 写入（或 dry-run 成功）；2 日志不可用（不存在、既无 OK 也无 FAIL）；
#         3 台账不可写或本身不是台账格式。

import argparse
import datetime
import os
import re
import subprocess
import sys

DEFAULT_LEDGER = '回归台账.md'
GIT_CANDIDATES = [
    'git',
    '/mnt/c/Program Files/Git/cmd/git.exe',
    'C:/Program Files/Git/cmd/git.exe',
]

TITLE = '# 回归台账\n\n' \
        '每次全回归一行。只记事实（日期、提交、项数与失败项），不写主观判断；\n' \
        '同一提交重复跑会在台账里留下多行——那正是“什么时候开始不稳”的线索。\n\n' \
        '| 日期 | 提交 | 总项 | 通过 | 失败 | 失败项 | 备注 |\n' \
        '|---|---|---|---|---|---|---|\n'


def git_short():
    for cand in GIT_CANDIDATES:
        try:
            r = subprocess.run([cand, 'rev-parse', '--short', 'HEAD'],
                               capture_output=True, text=True, timeout=10)
            if r.returncode == 0 and r.stdout.strip():
                return r.stdout.strip()
        except Exception:
            continue
    return 'unknown'


def parse_log(path):
    if not os.path.exists(path):
        return None, '日志不存在'
    ok = 0
    fails = []
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            if '[OK]' in line:
                ok += 1
            elif '[FAIL]' in line:
                fails.append(re.sub(r'\s+', ' ', line.strip()))
    if ok == 0 and not fails:
        return None, '日志里既没有 [OK] 也没有 [FAIL]，不像是回归输出'
    return (ok, fails), None


def short(text, limit=90):
    text = text.replace('|', '\\|')
    return text if len(text) <= limit else text[:limit] + '…'


def ensure_ledger(path):
    if not os.path.exists(path):
        with open(path, 'w', encoding='utf-8') as f:
            f.write(TITLE)
        return True
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        head = f.read(4096)
    return '| 日期 | 提交 | 总项 |' in head


def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument('--log', required=True, help='regress.sh 的完整输出')
    ap.add_argument('--ledger', default=DEFAULT_LEDGER)
    ap.add_argument('--date', default='', help='缺省取今天（YYYY-MM-DD）')
    ap.add_argument('--note', default='')
    ap.add_argument('--dry-run', action='store_true')
    args = ap.parse_args()

    parsed, why = parse_log(args.log)
    if parsed is None:
        print('regress-log: %s' % why, file=sys.stderr)
        return 2
    ok, fails = parsed
    date = args.date or datetime.date.today().isoformat()
    commit = git_short()
    total = ok + len(fails)
    fail_text = '—' if not fails else short('；'.join(fails[:3]) + ('…' if len(fails) > 3 else ''))
    row = '| %s | `%s` | %d | %d | %d | %s | %s |\n' % (
        date, commit, total, ok, len(fails), fail_text, args.note.replace('|', '\\|'))

    if args.dry_run:
        print(row, end='')
        return 0

    if not ensure_ledger(args.ledger):
        print('regress-log: %s 不是台账格式，拒绝追加（避免把台账写成日志堆）' % args.ledger,
              file=sys.stderr)
        return 3
    try:
        with open(args.ledger, 'a', encoding='utf-8') as f:
            f.write(row)
    except OSError as e:
        print('regress-log: 写入失败：%s' % e, file=sys.stderr)
        return 3

    print('regress-log: 记入 %s（%s，%d 项，失败 %d）' % (args.ledger, date, total, len(fails)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
