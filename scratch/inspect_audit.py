import sys, json, collections

path = sys.argv[1]
suite = sys.argv[2] if len(sys.argv) > 2 else None
d = json.load(open(path, encoding="utf-8", errors="replace"))
fails = [t for t in d["failures"] if not suite or t["suite"] == suite]
print(f"Fails ({suite or 'all'}): {len(fails)}")

z = [t for t in fails if t["subtests_passed"] == 0]
print(f"0-pass fails: {len(z)}")
zc = collections.Counter(t["error"][:85] for t in z)
for k, v in zc.most_common(20):
    print(f"  {v:3d}x {k}")

print("--- Sample 0-pass files ---")
for t in z[:35]:
    print(f"  {t['subtests_passed']:4d}/{t['subtests_total']:<4d} {t['file']} | {t['error'][:85]}")

print("--- Remaining non-near non-zero fails (sample 35) ---")
mid = [t for t in fails if 0 < t["subtests_passed"] < t["subtests_total"] * 0.75]
print(f"Mid fails: {len(mid)}")
for t in sorted(mid, key=lambda x: x["subtests_total"] - x["subtests_passed"])[:35]:
    print(f"  {t['subtests_passed']:4d}/{t['subtests_total']:<4d} {t['file']} | {t['error'][:85]}")
