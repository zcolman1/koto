#!/usr/bin/env python3
"""Sum R1_PROFILE samples by function: profsum.py <unstripped r1player> <prof.txt> [top]
Phases (prof.h): 0 other UI work, 1 before render (input, anims, layout), 2 render, 3 pan."""
import sys, bisect, subprocess, collections
nm = sys.argv[3] if False else None
binary, prof = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 25
out = subprocess.run([__import__('os').path.expanduser('~/x-tools/mipsel-r1-linux-gnu/bin/mipsel-r1-linux-gnu-nm'), '-n', '-C', binary],
                     capture_output=True, text=True).stdout
addrs, names = [], []
for l in out.splitlines():
    f = l.split(maxsplit=2)
    if len(f) == 3 and f[1] in 'tTwW':
        addrs.append(int(f[0], 16)); names.append(f[2])
by = collections.defaultdict(collections.Counter)
tot = collections.Counter()
for l in open(prof):
    ph, ui, pc = l.split()
    pc = int(pc, 16)
    i = bisect.bisect_right(addrs, pc) - 1
    name = names[i] if i >= 0 and pc < 0x10000000 else '[lib/kernel]'
    key = ('ui' if ui == '1' else 'bg') + ':' + ph
    by[key][name] += 1; tot[key] += 1
labels = {'0': 'other', '1': 'before', '2': 'render', '3': 'pan'}
for key in sorted(tot):
    t, ph = key.split(':')
    print(f"== {t} {labels.get(ph, ph)}: {tot[key]} ms")
    for name, n in by[key].most_common(top if t == 'ui' else 8):
        print(f"  {n:6} {100*n/tot[key]:5.1f}%  {name}")
