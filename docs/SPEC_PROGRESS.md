# Gravity — Spesifikasyon & WPT İlerleme Panosu

- **Son Güncelleme (UTC):** `2026-12-20 17:49`
- **Gravity Commit:** `2909f8f`  |  **WPT Commit (pinli):** `55076cd3`
- **İndirilen WPT Suitesi:** `34 / 34` (`100.0%`)  |  **Runner Bağlı Suite:** `30 / 34` (`88.2%`)
- **Toplam Test Dosyası:** `21899` (`reftest=12602`, `testharness=7491`, `diğer=1806`)

## 0. Genel Yüzdelik İlerleme Özeti

| Alan | Geçen / Toplam | Yüzde | İlerleme |
| :--- | :---: | :---: | :--- |
| Çekirdek (Tokenizer + Tree + URL/IDNA) | `31888 / 31888` | **`100.00%`** | `██████████` |
| CSS Layout Reftest (koşulan) | `1330 / 1330` | **`100.00%`** | `██████████` |
| SVG 2 WPT Reftest (gerçek non-blank) | `675 / 712` | **`94.80%`** | `█████████░` |
| SVG 2 WPT Reftest (ham toplam) | `697 / 712` | **`97.89%`** | `██████████` |
| WPT Testharness (dosya) | `3481 / 5014` | **`69.43%`** | `███████░░░` |
| WPT Testharness (alt-test) | `149914 / 161316` | **`92.93%`** | `█████████░` |
| İndirilen WPT Havuzu Otomatik Kapsamı | `7056 / 21899` | **`32.22%`** | `███░░░░░░░` |
| Gerçek Dünya Benzerliği (Mean SSIM) | `0.6855` (8/10 site) | **`68.55%`** | `███████░░░` |

## 1. Mevcut Otomatik Uyumluluk Kapıları

| Grup | Metrik | Geçen / Toplam | Oran | İlerleme | Durum |
| :--- | :--- | :---: | :---: | :--- | :---: |
| HTML Tokenizer | `tokens` | `7046 / 7046` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tokenizer | `error-codes` | `7046 / 7046` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tokenizer | `line-col` | `2779 / 2779` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tokenizer | `streaming` | `7030 / 7030` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tokenizer | `xmlViolation` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tree | `full-encoding-parser` | `82 / 82` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tree | `wpt-tree-conformance` | `1973 / 1973` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tree | `wpt-tree-dualmode` | `1931 / 1931` | **`100.00%`** | `██████████` | PASS 100% |
| HTML Tree | `wpt-html-template-parse` | `19 / 19` | **`100.00%`** | `██████████` | PASS 100% |
| URL / IDNA | `wpt-url-conformance` | `915 / 915` | **`100.00%`** | `██████████` | PASS 100% |
| URL / IDNA | `wpt-idna-toascii` | `87 / 87` | **`100.00%`** | `██████████` | PASS 100% |
| URL / IDNA | `wpt-idna-v2` | `2676 / 2676` | **`100.00%`** | `██████████` | PASS 100% |
| URL / IDNA | `wpt-url-setters` | `284 / 284` | **`100.00%`** | `██████████` | PASS 100% |
| URL / IDNA | `wpt-percent-encoding` | `16 / 16` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `wpt-css-reftests` | `1330 / 1330` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:selectors` | `91 / 91` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:css-cascade` | `31 / 31` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:css-values` | `88 / 88` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:css-flexbox` | `534 / 534` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:css-grid` | `440 / 440` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:css-tables` | `75 / 75` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest | `reftest:css-position` | `71 / 71` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:animations` | `20 / 20` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:as-image` | `3 / 4` | **`75.00%`** | `████████░░` | PARTIAL |
| SVG 2 Reftest | `svg:coordinate-systems` | `28 / 28` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:embedded` | `33 / 33` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:extensibility` | `19 / 19` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:fonts` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:geometry` | `25 / 25` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:interact` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:layout` | `10 / 10` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:linking` | `71 / 71` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:painting` | `131 / 138` | **`94.93%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:path` | `24 / 24` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:pservers` | `41 / 41` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:render` | `27 / 27` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:scripted` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:shapes` | `29 / 29` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:struct` | `57 / 57` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:styling` | `94 / 94` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:text` | `81 / 88` | **`92.05%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:top-level-document` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `wpt-svg-reftests (non-blank)` | `675 / 712` | **`94.80%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `wpt-svg-reftests (raw)` | `697 / 712` | **`97.89%`** | `██████████` | PARTIAL |
| WPT Testharness | `dom (files)` | `514 / 514` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `dom (subtests)` | `58072 / 58072` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `html (files)` | `65 / 66` | **`98.48%`** | `██████████` | PARTIAL |
| WPT Testharness | `html (subtests)` | `2821 / 2822` | **`99.96%`** | `██████████` | PARTIAL |
| WPT Testharness | `fetch (files)` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `fetch (subtests)` | `10 / 10` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `css (files)` | `2898 / 4430` | **`65.42%`** | `███████░░░` | PARTIAL |
| WPT Testharness | `css (subtests)` | `89011 / 100412` | **`88.65%`** | `█████████░` | PARTIAL |
| WPT Testharness | `TOTAL (files)` | `3481 / 5014` | **`69.43%`** | `███████░░░` | PARTIAL |
| WPT Testharness | `TOTAL (subtests)` | `149914 / 161316` | **`92.93%`** | `█████████░` | PARTIAL |

## 2. İndirilen Tüm WPT Test Havuzu Envanteri

| WPT Yolu | Spesifikasyon | Gerçek Dünya Etkisi | Runner | Toplam | Havuz Payı | Reftest | Testharness | Diğer |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `html/syntax/parsing` | HTML §13.2 | Core parsing | BAGLI | `85` | `0.4%` | `0` | `66` | `19` |
| `html/semantics/embedded-content` | HTML §4.8 | wikipedia, sqlite (<img>, <picture>, srcset) | BEKLIYOR | `869` | `4.0%` | `55` | `751` | `63` |
| `html/semantics/forms` | HTML §4.10 | rust, showcase (<select>, <input>, <button>) | BEKLIYOR | `778` | `3.6%` | `159` | `534` | `85` |
| `url` | WHATWG URL | All navigation & subresource resolution | BEKLIYOR | `6` | `0.0%` | `0` | `6` | `0` |
| `dom` | WHATWG DOM | wikipedia Appearance panel & JS DOM | BAGLI | `765` | `3.5%` | `5` | `671` | `89` |
| `fetch/api/cors` | WHATWG Fetch | Subresource & CORS semantics | BAGLI | `4` | `0.0%` | `0` | `4` | `0` |
| `compat` | WHATWG Compat | -webkit-* aliases (mdn, real-world CSS) | BEKLIYOR | `48` | `0.2%` | `34` | `13` | `1` |
| `css/selectors` | Selectors 4 | All sites | BAGLI | `556` | `2.5%` | `228` | `304` | `24` |
| `css/css-cascade` | CSS Cascade 4/5 | All sites | BAGLI | `156` | `0.7%` | `52` | `94` | `10` |
| `css/css-values` | CSS Values 4 | All sites (calc, vh, em) | BAGLI | `553` | `2.5%` | `231` | `297` | `25` |
| `css/css-flexbox` | CSS Flexbox 1 | All sites | BAGLI | `1469` | `6.7%` | `1011` | `393` | `65` |
| `css/css-grid` | CSS Grid 1/2 | mdn, showcase, wikipedia | BAGLI | `2661` | `12.2%` | `1824` | `779` | `58` |
| `css/css-tables` | CSS Tables 3 | sqlite, curl, showcase | BAGLI | `363` | `1.7%` | `178` | `145` | `40` |
| `css/css-position` | CSS Position 3 | Sticky headers, popovers | BAGLI | `410` | `1.9%` | `258` | `123` | `29` |
| `css/css-sizing` | CSS Sizing 3/4 | All sites | BAGLI | `838` | `3.8%` | `605` | `218` | `15` |
| `css/css-align` | CSS Align 3 | Flex/Grid alignment | BAGLI | `314` | `1.4%` | `70` | `243` | `1` |
| `css/css-contain` | CSS Contain 2 | wikipedia, mdn | BAGLI | `618` | `2.8%` | `441` | `106` | `71` |
| `css/css-anchor-position` | CSS Anchor Pos 1 | Popovers, menus | BAGLI | `565` | `2.6%` | `247` | `272` | `46` |
| `css/css-multicol` | CSS Multicol 1 | Articles | BAGLI | `604` | `2.8%` | `341` | `101` | `162` |
| `css/css-writing-modes` | CSS Writing Modes 4 | example (RTL/CJK) | BAGLI | `578` | `2.6%` | `415` | `89` | `74` |
| `css/css-display` | CSS Display 3 | All sites | BAGLI | `137` | `0.6%` | `92` | `42` | `3` |
| `css/css-box` | CSS Box 4 | All sites | BAGLI | `95` | `0.4%` | `42` | `53` | `0` |
| `css/css-logical` | CSS Logical 1 | wikipedia, mdn | BAGLI | `92` | `0.4%` | `6` | `86` | `0` |
| `css/css-overflow` | CSS Overflow 3 | All sites | BAGLI | `1062` | `4.8%` | `748` | `255` | `59` |
| `css/css-color` | CSS Color 4/5 | mdn (light-dark), gradients | BAGLI | `347` | `1.6%` | `270` | `74` | `3` |
| `css/css-color-adjust` | CSS Color Adjust 1 | mdn (color-scheme, prefers-color-scheme) | BAGLI | `42` | `0.2%` | `25` | `16` | `1` |
| `css/css-backgrounds` | CSS Backgrounds 3 | showcase (100vh canvas, box-shadow, radius) | BAGLI | `689` | `3.1%` | `573` | `65` | `51` |
| `css/css-text` | CSS Text 3 | rust (uppercase), typography & wrapping | BAGLI | `1976` | `9.0%` | `1525` | `383` | `68` |
| `css/css-fonts` | CSS Fonts 4 | rust (@font-face, WOFF/WOFF2, weight) | BAGLI | `553` | `2.5%` | `357` | `179` | `17` |
| `css/css-masking` | CSS Masking 1 | mdn (::before/::after mask-image), clip-path | BAGLI | `602` | `2.7%` | `519` | `72` | `11` |
| `css/css-images` | CSS Images 3/4 | showcase (radial/conic gradients), object-fit | BAGLI | `552` | `2.5%` | `496` | `47` | `9` |
| `css/css-transforms` | CSS Transforms 1/2 | Icons, hero illustrations | BAGLI | `946` | `4.3%` | `791` | `112` | `43` |
| `css/css-pseudo` | CSS Pseudo 4 | mdn (::before/::after icons) | BAGLI | `383` | `1.7%` | `274` | `66` | `43` |
| `svg` | SVG 2 | w3c, curl, rust (path, fill, clipPath, transform) | BAGLI | `2183` | `10.0%` | `730` | `832` | `621` |
| **TOPLAM** | `34/34` suite | — | `88.2%` bağlı | **`21899`** | `100.0%` | **`12602`** | **`7491`** | **`1806`** |

## 3. Gerçek Dünya Piksel Kıyas Özeti (Gravity vs Chrome)

- **Referans:** `Google Chrome 159.0.8154.108`  |  **Viewport:** `1280x720`
- **Karşılaştırılan:** `8 / 10`  |  **Mean SSIM:** `0.6855`  |  **Median SSIM:** `0.7322`

| Site | Bant | SSIM | PSNR (dB) | Mismatch (tol) | MAE | G render | G load |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `mdn` | DIVERGENT | `0.1708` | `1.68` | `98.47%` | `203.12` | `6.29 ms` | `1966 ms` |
| `sqlite` | FAIR | `0.5882` | `9.94` | `21.72%` | `33.43` | `3.50 ms` | `4990 ms` |
| `curl` | FAIR | `0.7161` | `10.13` | `18.54%` | `30.88` | `9.00 ms` | `667 ms` |
| `w3c` | FAIR | `0.7255` | `12.51` | `27.14%` | `20.20` | `6.62 ms` | `2861 ms` |
| `rust` | FAIR | `0.7388` | `12.79` | `12.66%` | `17.80` | `2.86 ms` | `6216 ms` |
| `wikipedia` | GOOD | `0.7649` | `15.63` | `17.17%` | `12.47` | `14.89 ms` | `8065 ms` |
| `example` | GOOD | `0.8350` | `19.58` | `6.31%` | `5.45` | `1.57 ms` | `341 ms` |
| `lua` | EXCELLENT | `0.9443` | `21.36` | `19.09%` | `3.87` | `5.58 ms` | `3619 ms` |
| `cern` | FAIL | - | - | - | - | - | `chrome: [58624:30488:1219/193112.197:ERROR:net\cert\internal` |
| `python` | FAIL | - | - | - | - | - | `gravity: Timed out after 45s` |

## 4. Geliştirme İlerleme Geçmişi

<!-- HISTORY:START -->
| Tarih (UTC) | Gravity | WPT | Aşama / Not | WPT Havuzu | Conformance (%) | Mean SSIM (%) | Değişim (Δ) |
| :--- | :---: | :---: | :--- | :---: | :---: | :---: | :---: |
| `2026-12-19 21:01` | `b1124e6` | `55076cd3` | Faz 35 sonrası tam WPT baz ölçümü | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · th 64.98% (72.75% alt)` | `68.55%` (8/10) | `Δth — · ΔSSIM —` |
| `2026-12-19 21:36` | `19ccbe8` | `55076cd3` | Faz 36 — SVG 2 Rasterizer >= %40 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 40.45% (54.78% raw) · th 64.96% (72.70% alt)` | `70.35%` (8/10) | `Δsvg — · Δth -0.02% · ΔSSIM +1.80%` |
| `2026-12-19 23:11` | `19ccbe8` | `55076cd3` | Faz 37 — SVG 2 WPT Reftest >= %80 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 66.01% (80.06% raw) · th 64.94% (73.11% alt)` | `70.36%` (8/10) | `Δsvg +25.56% · Δth -0.02% · ΔSSIM +0.01%` |
| `2026-12-20 02:29` | `4bf7bef` | `55076cd3` | Faz 38 — SVG 2 WPT Reftest >= %90 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 86.38% (90.03% raw)` | `70.31%` (8/10) | `Δsvg +20.37% · Δth — · ΔSSIM -0.05%` |
| `2026-12-20 03:21` | `04e8517` | `55076cd3` | WPT SVG 93.82% (668/712, non_blank=645) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 90.59% (93.82% raw)` | `68.55%` (8/10) | `Δsvg +4.21% · Δth — · ΔSSIM -1.76%` |
| `2026-12-20 03:36` | `04e8517` | `55076cd3` | WPT SVG 95.08% (677/712, non_blank=654) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 91.85% (95.08% raw)` | `68.55%` (8/10) | `Δsvg +1.26% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 04:05` | `04e8517` | `55076cd3` | WPT SVG 96.21% (685/712, non_blank=662) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 92.98% (96.21% raw)` | `68.55%` (8/10) | `Δsvg +1.13% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 04:13` | `04e8517` | `55076cd3` | WPT SVG 96.63% (688/712, non_blank=665) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 93.40% (96.63% raw)` | `68.55%` (8/10) | `Δsvg +0.42% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 04:21` | `04e8517` | `55076cd3` | WPT SVG 97.05% (691/712, non_blank=668) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 93.82% (97.05% raw)` | `68.55%` (8/10) | `Δsvg +0.42% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 04:33` | `04e8517` | `55076cd3` | WPT SVG 97.33% (693/712, non_blank=670) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.10% (97.33% raw)` | `68.55%` (8/10) | `Δsvg +0.28% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 04:44` | `04e8517` | `55076cd3` | WPT SVG 97.47% (694/712, non_blank=671) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.24% (97.47% raw)` | `68.55%` (8/10) | `Δsvg +0.14% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 05:01` | `04e8517` | `55076cd3` | WPT SVG 96.91% honest (690/712, addr_idx + FreeSans + pre-line + tb-rl) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 93.68% (96.91% raw)` | `68.55%` (8/10) | `Δsvg -0.56% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 08:12` | `04e8517` | `55076cd3` | WPT SVG 96.91% honest (690/712, non_blank=667) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 93.68% (96.91% raw) · th 64.96% (73.00% alt)` | `68.55%` (8/10) | `Δsvg -0.00% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 10:19` | `04e8517` | `55076cd3` | WPT Testharness >= 80% subtests | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 93.68% (96.91% raw)` | `68.55%` (8/10) | `Δsvg -0.00% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 10:26` | `04e8517` | `55076cd3` | WPT Testharness 81.42% subtests | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 93.68% (96.91% raw) · th 65.38% (81.45% alt)` | `68.55%` (8/10) | `Δsvg -0.00% · Δth — · ΔSSIM -0.00%` |
| `2026-12-20 10:57` | `7271935` | `55076cd3` | baseline | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.52% (97.61% raw) · th 65.26% (81.29% alt)` | `68.55%` (8/10) | `Δsvg +0.84% · Δth -0.12% · ΔSSIM -0.00%` |
| `2026-12-20 11:06` | `7271935` | `55076cd3` | baseline | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.80% (97.89% raw) · th 65.36% (81.69% alt)` | `68.55%` (8/10) | `Δsvg +0.28% · Δth +0.10% · ΔSSIM -0.00%` |
| `2026-12-20 16:39` | `2909f8f` | `55076cd3` | Wave 29b WPT testharness | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.80% (97.89% raw) · th 67.57% (91.80% alt)` | `68.55%` (8/10) | `Δsvg +0.00% · Δth +2.21% · ΔSSIM -0.00%` |
| `2026-12-20 17:18` | `2909f8f` | `55076cd3` | Wave 32b WPT testharness | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.80% (97.89% raw) · th 69.47% (92.67% alt)` | `68.55%` (8/10) | `Δsvg +0.00% · Δth +1.90% · ΔSSIM -0.00%` |
| `2026-12-20 17:30` | `2909f8f` | `55076cd3` | Wave 33b WPT testharness | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.80% (97.89% raw) · th 69.37% (92.85% alt)` | `68.55%` (8/10) | `Δsvg +0.00% · Δth -0.10% · ΔSSIM -0.00%` |
| `2026-12-20 17:49` | `2909f8f` | `55076cd3` | Wave 35 WPT testharness | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 94.80% (97.89% raw) · th 69.43% (92.93% alt)` | `68.55%` (8/10) | `Δsvg +0.00% · Δth +0.06% · ΔSSIM -0.00%` |
<!-- HISTORY:END -->

## 5. Güncelleme Komutları

```powershell
# Sadece eksik WPT suitelerini indir (mevcut pinli WPT commit korunur):
python scripts\fetch_specs.py --wpt-only

# Conformance + WPT envanteri + görsel SSIM özetini docs/SPEC_PROGRESS.md içine kaydet:
python scripts\update_spec_progress.py --run-conformance --jobs 28 --label "Faz X"
```
