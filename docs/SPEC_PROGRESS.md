# Gravity — Spesifikasyon & WPT İlerleme Panosu

- **Son Güncelleme (UTC):** `2026-12-20 02:29`
- **Gravity Commit:** `4bf7bef`  |  **WPT Commit (pinli):** `55076cd3`
- **İndirilen WPT Suitesi:** `34 / 34` (`100.0%`)  |  **Runner Bağlı Suite:** `30 / 34` (`88.2%`)
- **Toplam Test Dosyası:** `21899` (`reftest=12602`, `testharness=7491`, `diğer=1806`)

## 0. Genel Yüzdelik İlerleme Özeti

| Alan | Geçen / Toplam | Yüzde | İlerleme |
| :--- | :---: | :---: | :--- |
| Çekirdek (Tokenizer + Tree + URL/IDNA) | `31888 / 31888` | **`100.00%`** | `██████████` |
| CSS Layout Reftest (koşulan) | `1330 / 1330` | **`100.00%`** | `██████████` |
| SVG 2 WPT Reftest (gerçek non-blank) | `615 / 712` | **`86.38%`** | `█████████░` |
| SVG 2 WPT Reftest (ham toplam) | `641 / 712` | **`90.03%`** | `█████████░` |
| İndirilen WPT Havuzu Otomatik Kapsamı | `2042 / 21899` | **`9.32%`** | `█░░░░░░░░░` |
| Gerçek Dünya Benzerliği (Mean SSIM) | `0.7031` (8/10 site) | **`70.31%`** | `███████░░░` |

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
| SVG 2 Reftest | `svg:coordinate-systems` | `20 / 28` | **`71.43%`** | `███████░░░` | PARTIAL |
| SVG 2 Reftest | `svg:embedded` | `30 / 33` | **`90.91%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:extensibility` | `14 / 19` | **`73.68%`** | `███████░░░` | PARTIAL |
| SVG 2 Reftest | `svg:fonts` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:geometry` | `25 / 25` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:interact` | `0 / 1` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| SVG 2 Reftest | `svg:layout` | `10 / 10` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:linking` | `69 / 71` | **`97.18%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `svg:painting` | `122 / 138` | **`88.41%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:path` | `23 / 24` | **`95.83%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `svg:pservers` | `40 / 41` | **`97.56%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `svg:render` | `26 / 27` | **`96.30%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `svg:scripted` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:shapes` | `27 / 29` | **`93.10%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:struct` | `51 / 57` | **`89.47%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:styling` | `79 / 94` | **`84.04%`** | `████████░░` | PARTIAL |
| SVG 2 Reftest | `svg:text` | `79 / 88` | **`89.77%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `svg:top-level-document` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `wpt-svg-reftests (non-blank)` | `615 / 712` | **`86.38%`** | `█████████░` | PARTIAL |
| SVG 2 Reftest | `wpt-svg-reftests (raw)` | `641 / 712` | **`90.03%`** | `█████████░` | PARTIAL |

> **Koşu Notları:**
> - `wpt-webplatform` (rc=-1) had unparsed summary: `Command '['C:\\Users\\Samet\\AiProjects\\Gravity\\build\\windows-RelWithDebInfo\\gravity_test_wpt_webplatform_conformance.exe', '--suite', 'all', '--full-pool', '--exclude-testdriv`
> - `wpt-webplatform` exited with code `-1`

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
- **Karşılaştırılan:** `8 / 10`  |  **Mean SSIM:** `0.7031`  |  **Median SSIM:** `0.7685`

| Site | Bant | SSIM | PSNR (dB) | Mismatch (tol) | MAE | G render | G load |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `mdn` | DIVERGENT | `0.1674` | `1.69` | `98.47%` | `202.92` | `6.31 ms` | `2180 ms` |
| `sqlite` | FAIR | `0.5926` | `10.01` | `21.48%` | `32.85` | `8.51 ms` | `5528 ms` |
| `rust` | FAIR | `0.7415` | `12.90` | `12.55%` | `17.46` | `4.87 ms` | `8422 ms` |
| `curl` | GOOD | `0.7653` | `11.54` | `15.12%` | `22.68` | `11.50 ms` | `821 ms` |
| `wikipedia` | GOOD | `0.7716` | `15.72` | `16.49%` | `12.18` | `22.40 ms` | `13715 ms` |
| `w3c` | GOOD | `0.8077` | `14.68` | `13.17%` | `12.67` | `6.99 ms` | `2451 ms` |
| `example` | GOOD | `0.8350` | `19.57` | `6.29%` | `5.45` | `2.00 ms` | `333 ms` |
| `lua` | EXCELLENT | `0.9438` | `21.36` | `18.84%` | `3.85` | `11.27 ms` | `3661 ms` |
| `cern` | FAIL | - | - | - | - | - | `chrome: [34536:50192:1220/052348.627:ERROR:net\cert\internal` |
| `python` | FAIL | - | - | - | - | - | `gravity: Timed out after 45s` |

## 4. Geliştirme İlerleme Geçmişi

<!-- HISTORY:START -->
| Tarih (UTC) | Gravity | WPT | Aşama / Not | WPT Havuzu | Conformance (%) | Mean SSIM (%) | Değişim (Δ) |
| :--- | :---: | :---: | :--- | :---: | :---: | :---: | :---: |
| `2026-12-19 21:01` | `b1124e6` | `55076cd3` | Faz 35 sonrası tam WPT baz ölçümü | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · th 64.98% (72.75% alt)` | `68.55%` (8/10) | `Δth — · ΔSSIM —` |
| `2026-12-19 21:36` | `19ccbe8` | `55076cd3` | Faz 36 — SVG 2 Rasterizer >= %40 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 40.45% (54.78% raw) · th 64.96% (72.70% alt)` | `70.35%` (8/10) | `Δsvg — · Δth -0.02% · ΔSSIM +1.80%` |
| `2026-12-19 23:11` | `19ccbe8` | `55076cd3` | Faz 37 — SVG 2 WPT Reftest >= %80 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 66.01% (80.06% raw) · th 64.94% (73.11% alt)` | `70.36%` (8/10) | `Δsvg +25.56% · Δth -0.02% · ΔSSIM +0.01%` |
| `2026-12-20 02:29` | `4bf7bef` | `55076cd3` | Faz 38 — SVG 2 WPT Reftest >= %90 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 86.38% (90.03% raw)` | `70.31%` (8/10) | `Δsvg +20.37% · Δth — · ΔSSIM -0.05%` |
<!-- HISTORY:END -->

## 5. Güncelleme Komutları

```powershell
# Sadece eksik WPT suitelerini indir (mevcut pinli WPT commit korunur):
python scripts\fetch_specs.py --wpt-only

# Conformance + WPT envanteri + görsel SSIM özetini docs/SPEC_PROGRESS.md içine kaydet:
python scripts\update_spec_progress.py --run-conformance --jobs 28 --label "Faz X"
```
