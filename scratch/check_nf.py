import json, re, os

with open('scratch/wpt_core_audit.json', encoding='utf-8') as f:
    d = json.load(f)

for suite in ('css', 'dom'):
    nf = [r for r in d['failures'] if r['suite'] == suite and 'not a function' in r['error']]
    print(f"=== {suite.upper()} 'not a function': {len(nf)} files ===")
    for r in nf[:8]:
        p = os.path.join('third_party/specs/wpt', r['file'])
        txt = open(p, 'r', encoding='utf-8', errors='ignore').read()
        print(" FILE:", r['file'])
        # Print short lines mentioning method calls or scripts
        lines = [l.strip() for l in txt.splitlines() if '(' in l and ('<' not in l or '<script' in l)]
        for l in lines[:8]:
            print("   ", l[:110])
