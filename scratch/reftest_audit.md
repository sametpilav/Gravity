# WPT CSS Reftest Pixel-Diff Report (full-pool)

- **Total:** `1283 / 1330` (`96.47%`, pool=1330)
- **Elapsed:** `1673.55 ms` (`794.72 tests/s`)

| Category | Pool | Run | Passed | Failed | Pass % | Max Diff px | Sum Diff px | Max Ch | Elapsed (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `selectors` | 91 | 91 | 91 | 0 | 100.00% | 0 | 0 | 0 | 124.85 |
| `css-cascade` | 31 | 31 | 31 | 0 | 100.00% | 0 | 0 | 0 | 40.21 |
| `css-values` | 88 | 88 | 88 | 0 | 100.00% | 0 | 0 | 0 | 121.21 |
| `css-flexbox` | 534 | 534 | 534 | 0 | 100.00% | 0 | 0 | 0 | 564.15 |
| `css-grid` | 440 | 440 | 393 | 47 | 89.32% | 130528 | 952966 | 255 | 608.88 |
| `css-tables` | 75 | 75 | 75 | 0 | 100.00% | 0 | 0 | 0 | 103.18 |
| `css-position` | 71 | 71 | 71 | 0 | 100.00% | 0 | 0 | 0 | 108.26 |

## Remaining Edge Cases (47)

| Category | Test | Diff px | Max Ch | BBox | Test RGB | Ref RGB |
| --- | --- | ---: | ---: | --- | --- | --- |
| `css-grid` | `css/css-grid/alignment/grid-baseline-justify-001.html` | 200 | 255 | `155..230,128..137` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/alignment/grid-item-content-baseline-001.html` | 2604 | 255 | `74..434,313..446` | `(255,255,255)` | `(0,0,0)` |
| `css-grid` | `css/css-grid/alignment/grid-item-content-baseline-002.html` | 1360 | 255 | `112..643,436..563` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/alignment/grid-item-content-baseline-003.html` | 2016 | 255 | `74..432,313..446` | `(255,255,255)` | `(0,0,0)` |
| `css-grid` | `css/css-grid/alignment/grid-item-content-baseline-004.html` | 2476 | 255 | `74..432,313..446` | `(255,255,255)` | `(0,0,0)` |
| `css-grid` | `css/css-grid/alignment/grid-item-mixed-baseline-001.html` | 1584 | 255 | `3..340,553..594` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/alignment/grid-item-mixed-baseline-004.html` | 830 | 255 | `3..470,6..106` | `(0,0,0)` | `(0,255,0)` |
| `css-grid` | `css/css-grid/alignment/self-baseline/grid-self-baseline-horiz-007.html` | 750 | 128 | `237..321,189..350` | `(128,128,128)` | `(0,0,0)` |
| `css-grid` | `css/css-grid/alignment/self-baseline/grid-self-baseline-vertical-lr-007.html` | 420 | 128 | `242..326,269..350` | `(0,0,0)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/alignment/self-baseline/grid-self-baseline-vertical-rl-007.html` | 750 | 128 | `309..393,189..350` | `(128,128,128)` | `(0,0,0)` |
| `css-grid` | `css/css-grid/firefox-bug-1881495.html` | 2820 | 255 | `12..169,12..71` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/grid-definition/grid-template-rows-fit-content-001.html` | 18405 | 255 | `8..634,54..521` | `(128,128,128)` | `(255,165,0)` |
| `css-grid` | `css/css-grid/grid-items/grid-item-percentage-sizes-003.html` | 420 | 255 | `45..74,32..244` | `(0,255,255)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/abs-pos-001.html` | 3444 | 255 | `304..410,20..131` | `(255,255,255)` | `(192,192,192)` |
| `css-grid` | `css/css-grid/subgrid/abs-pos-002.html` | 102 | 192 | `237..242,56..72` | `(192,192,192)` | `(255,255,0)` |
| `css-grid` | `css/css-grid/subgrid/baseline-001.html` | 600 | 255 | `1..30,234..327` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/grid-gap-002.html` | 3082 | 255 | `0..799,64..129` | `(255,255,0)` | `(173,216,230)` |
| `css-grid` | `css/css-grid/subgrid/grid-gap-003.html` | 462 | 255 | `11..58,16..70` | `(0,0,0)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/grid-gap-004.html` | 50492 | 255 | `0..349,0..309` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/grid-gap-007.html` | 111425 | 255 | `0..349,0..321` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/grid-gap-008.html` | 130528 | 211 | `3..302,3..502` | `(128,128,128)` | `(211,211,211)` |
| `css-grid` | `css/css-grid/subgrid/grid-gap-009.html` | 95000 | 211 | `3..302,3..402` | `(128,128,128)` | `(211,211,211)` |
| `css-grid` | `css/css-grid/subgrid/independent-formatting-context.html` | 60000 | 255 | `0..743,0..219` | `(255,0,0)` | `(0,128,0)` |
| `css-grid` | `css/css-grid/subgrid/item-percentage-height-001.html` | 900 | 83 | `21..120,94..236` | `(211,211,211)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/line-names-006.html` | 3816 | 128 | `79..237,12..167` | `(192,192,192)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/line-names-008.html` | 1579 | 192 | `42..105,12..341` | `(192,192,192)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/line-names-010.html` | 16276 | 192 | `0..634,12..263` | `(128,128,128)` | `(192,192,192)` |
| `css-grid` | `css/css-grid/subgrid/line-names-011.html` | 1908 | 255 | `0..158,12..23` | `(192,192,192)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/line-names-012.html` | 741 | 128 | `43..99,310..322` | `(192,192,192)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/orthogonal-writing-mode-001.html` | 7747 | 255 | `8..791,75..263` | `(211,211,211)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/orthogonal-writing-mode-002.html` | 62380 | 255 | `8..791,25..431` | `(128,128,128)` | `(255,192,203)` |
| `css-grid` | `css/css-grid/subgrid/orthogonal-writing-mode-005.html` | 43008 | 255 | `0..774,0..197` | `(255,255,255)` | `(0,0,0)` |
| `css-grid` | `css/css-grid/subgrid/orthogonal-writing-mode-006.html` | 12750 | 255 | `5..99,315..599` | `(255,192,203)` | `(0,255,255)` |
| `css-grid` | `css/css-grid/subgrid/placement-implicit-001.html` | 5379 | 255 | `0..286,0..49` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/repeat-auto-fill-002.html` | 61539 | 255 | `0..774,33..325` | `(0,0,0)` | `(255,192,203)` |
| `css-grid` | `css/css-grid/subgrid/repeat-auto-fill-003.html` | 63279 | 255 | `0..774,41..325` | `(255,192,203)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/repeat-auto-fill-004.html` | 60819 | 255 | `0..774,33..325` | `(0,0,0)` | `(255,192,203)` |
| `css-grid` | `css/css-grid/subgrid/repeat-auto-fill-005.html` | 9000 | 128 | `20..732,0..33` | `(0,0,0)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/repeat-auto-fill-007.html` | 9000 | 128 | `20..732,0..33` | `(0,0,0)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/scrollbar-gutter-001.html` | 9750 | 255 | `107..186,62..387` | `(255,255,255)` | `(0,0,255)` |
| `css-grid` | `css/css-grid/subgrid/scrollbar-gutter-002.html` | 9750 | 255 | `107..186,62..387` | `(255,255,255)` | `(0,0,255)` |
| `css-grid` | `css/css-grid/subgrid/subgrid-baseline-002.html` | 600 | 255 | `1..30,31..137` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/subgrid-baseline-003.html` | 832 | 255 | `58..89,0..44` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/subgrid-baseline-004.html` | 832 | 255 | `50..81,0..44` | `(0,0,0)` | `(255,255,255)` |
| `css-grid` | `css/css-grid/subgrid/subgrid-stretch.html` | 65755 | 255 | `0..752,0..463` | `(255,255,255)` | `(0,0,255)` |
| `css-grid` | `css/css-grid/subgrid/writing-directions-001.html` | 2740 | 128 | `40..127,55..132` | `(0,0,0)` | `(128,128,128)` |
| `css-grid` | `css/css-grid/subgrid/writing-directions-002.html` | 12816 | 255 | `10..722,52..133` | `(255,255,255)` | `(31,31,31)` |
