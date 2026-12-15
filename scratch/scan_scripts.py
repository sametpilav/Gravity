import os, re, collections, urllib.parse

wpt_root = 'third_party/specs/wpt'
counts = collections.Counter()
for sub in ('fetch', 'html/syntax/parsing', 'css', 'dom'):
    base = os.path.join(wpt_root, sub)
    for root, _, files in os.walk(base):
        for fn in files:
            if not fn.endswith('.html'): continue
            p = os.path.join(root, fn)
            rel_dir = os.path.relpath(root, wpt_root).replace('\\', '/')
            txt = open(p, 'r', encoding='utf-8', errors='ignore').read()
            if 'testdriver.js' in txt: continue
            for m in re.finditer(r'<script[^>]+src=["\']([^"\']+)["\']', txt, re.I):
                src = m.group(1)
                if src.startswith('http') or src.startswith('//'): continue
                if src.startswith('/'):
                    path = src.split('?')[0]
                else:
                    path = urllib.parse.urljoin('/' + rel_dir + '/', src).split('?')[0]
                cand = os.path.join(wpt_root, path.lstrip('/'))
                if not os.path.isfile(cand):
                    counts[path] += 1
for k, v in counts.most_common(35):
    print(f'{v:5d} {k}')
