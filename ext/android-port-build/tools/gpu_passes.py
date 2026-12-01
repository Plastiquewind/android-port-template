"""Summarise a Turnip MESA_GPU_TRACES=print file: GPU time per render-pass kind (size, attachments, depth, bytes
per pixel), per frame. usage: python passes.py trace.txt [seconds to skip at the start]"""
import sys
import re, sys, collections

sys.path.insert(0, str(Path(__file__).resolve().parent))
import port

ROOT = port.GAME   # the game repository (tools/port.py)

line_re = re.compile(r'^(\d{16})\s+[+-]\d+: (start|end)_(\w+)(?::\s*(.*))?$')
passes, cur = [], None
for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
    m = line_re.match(line)
    if not m:
        continue
    ns, edge, what, rest = int(m[1]), m[2], m[3], m[4] or ''
    if what == 'render_pass':
        kv = dict(re.findall(r'(\w+)=([^,]*)', rest))
        if edge == 'start':
            cur = {'t0': ns, 'w': kv.get('width'), 'h': kv.get('height'), 'att': kv.get('attachment_count'),
                   'depth': kv.get('hasDepth'), 'cpp': kv.get('storeCPP'), 'load': kv.get('loadCPP'), 'draws': 0}
        elif cur:
            cur['t1'] = ns; cur['draws'] = int(kv.get('drawCount', 0) or 0)
            passes.append(cur); cur = None
skip = float(sys.argv[2]) if len(sys.argv) > 2 else 0
t_first = passes[0]['t0']
passes = [p for p in passes if p['t0'] - t_first >= skip * 1e9 and p['t1'] >= p['t0']]
span = (passes[-1]['t1'] - passes[0]['t0']) / 1e9
busy = sum(p['t1'] - p['t0'] for p in passes) / 1e9
# frames: count the 1280x720 single-attachment passes that store 4 bytes (the swapchain-sized final pass)
by = collections.defaultdict(lambda: [0, 0, 0])
for p in passes:
    k = (p['w'], p['h'], p['att'], p['depth'], p['cpp'], p['load'])
    by[k][0] += 1; by[k][1] += p['t1'] - p['t0']; by[k][2] += p['draws']
print(f"{len(passes)} passes over {span:.1f} s; render-pass GPU time {busy:.2f} s ({100*busy/span:.0f}% of wall)")
print(f"{'w x h':>11} att depth cpp load  count  ms/s   share  avg_us  draws/pass")
for k, (n, t, d) in sorted(by.items(), key=lambda kv: -kv[1][1])[:18]:
    w, h, att, depth, cpp, load = k
    print(f"{w:>5}x{h:<5} {att:>3} {depth:>5} {cpp:>3} {load:>4} {n:>6} {t/1e6/span:6.2f} {100*t/1e9/busy:6.1f}% {t/n/1e3:7.1f} {d/n:8.1f}")
