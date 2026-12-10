#!/usr/bin/env python3
# 0.65: the firmware's deepest stack, from the compiler's frame sizes (-fstack-usage,
# the .su files) and the calls in the linked code: the longest chain from main.
# (0.63 and 0.64 passed the old fixed check, 1.4 KB free, and still overran the
# stack into the .bss's last variables when the Pi's start ran under mcd_load.)
# usage: stack_peak.py fw.elf build_dir room  -> exit 1 if peak + 64 > room
import re, sys, glob, os, subprocess
elf, bdir, room = sys.argv[1], sys.argv[2], int(sys.argv[3])
fr = {}
for f in glob.glob(os.path.join(bdir, '**', '*.su'), recursive=True):
    for l in open(f):
        p = l.strip().split('\t')
        n = p[0].split(':')[-1]
        fr[n] = max(fr.get(n, 0), int(p[1]))
dis = subprocess.run(['llvm-objdump', '-d', '--no-show-raw-insn', elf], capture_output=True, text=True).stdout
calls, cur, indirect = {}, None, set()
for l in dis.splitlines():
    m = re.match(r'^[0-9a-f]+ <(.+)>:', l)
    if m:
        if not m.group(1).startswith('.L'): cur = m.group(1); calls.setdefault(cur, set())
        continue
    if cur is None: continue
    m = re.search(r'\t(jal|j|c\.jal|c\.j|tail|call)\t.*<([^>+]+)(\+0x[0-9a-f]+)?>', l)
    if m and m.group(2) != cur and not m.group(2).startswith('.L'): calls[cur].add(m.group(2))
    if re.search(r'\t(jalr|c\.jalr)\t', l) and not re.search(r'\tjalr\tzero, 0\(ra\)|\tret', l): indirect.add(cur)
sys.setrecursionlimit(10000)
memo = {}
def peak(f, stack=()):
    if f in stack: return 0, [f + '(again)']
    if f in memo: return memo[f]
    best = (0, [])
    for c in calls.get(f, ()):
        v = peak(c, stack + (f,))
        if v[0] > best[0]: best = v
    r = (fr.get(f, 0) + best[0], [f] + best[1]); memo[f] = r
    return r
p, path = peak('main')
print('stack: %d bytes at most (%s), %d free' % (p, ' > '.join(path[:6]) + ' ...', room))
if indirect: print('stack: calls through pointers in', ', '.join(sorted(indirect)), '(not followed)')
sys.exit(1 if p + 64 > room else 0)
