import json, collections

with open('scratch/wpt_core_audit.json', encoding='utf-8') as f:
    d = json.load(f)

for suite in ('fetch', 'html', 'css', 'dom'):
    fails = [r for r in d['failures'] if r['suite'] == suite]
    s = d['suites'][suite]
    print(f"=== {suite.upper()}: {s['core_files_passed']}/{s['core_files_total']} files, {s['core_subtests_passed']}/{s['core_subtests_total']} subtests ===")
    if suite == 'fetch':
        for r in fails:
            print(' ', r['file'], f"{r['subtests_passed']}/{r['subtests_total']}", 'err=', r['error'])
    else:
        cats = collections.Counter()
        examples = {}
        zero_sub = 0
        partial = 0
        for r in fails:
            if r['subtests_total'] == 0: zero_sub += 1
            else: partial += 1
            err = r['error'].strip()
            if not err:
                err = f"NO_JS_ERR ({r['subtests_passed']}/{r['subtests_total']})"
            key = err.splitlines()[0][:110]
            cats[key] += 1
            examples.setdefault(key, f"{r['file']} ({r['subtests_passed']}/{r['subtests_total']})")
        print(f"  (zero_subtests={zero_sub}, partial_subtests={partial})")
        for k, cnt in cats.most_common(20):
            print(f"  [{cnt:4d}] {k}  (e.g. {examples[k]})")
