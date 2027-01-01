# Gravity — Spesifikasyon & WPT İlerleme Panosu

- **Son Güncelleme (UTC):** `2027-01-01 01:50`
- **Gravity Commit:** `6a4e261`  |  **WPT Commit (pinli):** `55076cd3`
- **İndirilen WPT Suitesi:** `34 / 34` (`100.0%`)  |  **Runner Bağlı Suite:** `34 / 34` (`100.0%`)
- **Toplam Test Dosyası:** `21899` (`reftest=12602`, `testharness=7491`, `diğer=1806`)

## 0. Genel Yüzdelik İlerleme Özeti

| Alan | Geçen / Toplam | Yüzde | İlerleme |
| :--- | :---: | :---: | :--- |
| Çekirdek (Tokenizer + Tree + URL/IDNA) | `31888 / 31888` | **`100.00%`** | `██████████` |
| CSS Layout Reftest (çekirdek 7-suite kapısı) | `1330 / 1330` | **`100.00%`** | `██████████` |
| CSS Layout Reftest (genişletilmiş 20-suite havuzu) | `4293 / 5519` | **`77.79%`** | `████████░░` |
| WPT Ek Statik Reftest (webfont/HTML/SVG/XHTML/orthogonal) | `878 / 2073` | **`42.35%`** | `████░░░░░░` |
| WPT Betikli Reftest (QuickJS `<script>` CSS/HTML/DOM) | `843 / 1650` | **`51.09%`** | `█████░░░░░` |
| WPT Crashtest Havuzu (34 suite kararlılık kapısı) | `870 / 870` | **`100.00%`** | `██████████` |
| SVG 2 WPT Reftest (dürüst: non-blank + spec-blank) | `705 / 712` (non_blank=686, spec_blank=19, real_blank=0) | **`99.02%`** | `██████████` |
| SVG 2 WPT Reftest (ham toplam) | `705 / 712` | **`99.02%`** | `██████████` |
| WPT Testharness (çekirdek 9-suite dosya) | `5979 / 6708` | **`89.13%`** | `█████████░` |
| WPT Testharness (çekirdek 9-suite alt-test) | `197068 / 201135` | **`97.98%`** | `██████████` |
| WPT Testharness Ek Havuz (`testdriver` + `.svg`/`.htm`/`.xhtml` dosya) | `191 / 771` | **`24.77%`** | `██░░░░░░░░` |
| WPT Testharness Ek Havuz (alt-test) | `2574 / 4308` | **`59.75%`** | `██████░░░░` |
| WPT Üretilen JS Testleri (`.window.js`/`.any.js`, ayrı havuz) | `47 / 172`, alt-test `6525/7170` (91.00%) | **`27.33%`** | `███░░░░░░░` |
| İndirilen WPT Havuzu Otomatik Kapsamı | `19633 / 21899` | **`89.65%`** | `█████████░` |
| Gerçek Dünya Benzerliği (Mean SSIM) | `0.9416` (10/10 site) | **`94.16%`** | `█████████░` |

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
| CSS Reftest (Ext) | `wpt-css-reftests-extended` | `4293 / 5519` | **`77.79%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-sizing` | `107 / 126` | **`84.92%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-align` | `40 / 48` | **`83.33%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-contain` | `209 / 215` | **`97.21%`** | `██████████` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-anchor-position` | `66 / 77` | **`85.71%`** | `█████████░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-multicol` | `166 / 225` | **`73.78%`** | `███████░░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-writing-modes` | `760 / 897` | **`84.73%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-display` | `96 / 104` | **`92.31%`** | `█████████░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-box` | `7 / 7` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Ext) | `reftest-ext:css-logical` | `5 / 5` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Ext) | `reftest-ext:css-overflow` | `358 / 477` | **`75.05%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-color` | `299 / 304` | **`98.36%`** | `██████████` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-color-adjust` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Ext) | `reftest-ext:css-backgrounds` | `328 / 455` | **`72.09%`** | `███████░░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-text` | `746 / 1083` | **`68.88%`** | `███████░░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-fonts` | `36 / 96` | **`37.50%`** | `████░░░░░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-masking` | `195 / 274` | **`71.17%`** | `███████░░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-images` | `187 / 313` | **`59.74%`** | `██████░░░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-transforms` | `579 / 685` | **`84.53%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:css-pseudo` | `83 / 102` | **`81.37%`** | `████████░░` | PARTIAL |
| CSS Reftest (Ext) | `reftest-ext:compat` | `22 / 22` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `wpt-css-reftests-extra` | `878 / 2073` | **`42.35%`** | `████░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:compat` | `7 / 7` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-anchor-position` | `0 / 1` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-backgrounds` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-cascade` | `3 / 3` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-color-adjust` | `6 / 14` | **`42.86%`** | `████░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-contain` | `16 / 17` | **`94.12%`** | `█████████░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-display` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-flexbox` | `26 / 99` | **`26.26%`** | `███░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-fonts` | `121 / 248` | **`48.79%`** | `█████░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-grid` | `443 / 885` | **`50.06%`** | `█████░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-images` | `5 / 100` | **`5.00%`** | `░░░░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-masking` | `57 / 120` | **`47.50%`** | `█████░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-multicol` | `3 / 3` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-overflow` | `12 / 30` | **`40.00%`** | `████░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-position` | `3 / 3` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-pseudo` | `0 / 4` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-sizing` | `11 / 24` | **`45.83%`** | `█████░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-tables` | `1 / 4` | **`25.00%`** | `██░░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-text` | `82 / 288` | **`28.47%`** | `███░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-transforms` | `6 / 6` | **`100.00%`** | `██████████` | PASS 100% |
| CSS Reftest (Extra) | `reftest-extra:css/css-values` | `13 / 33` | **`39.39%`** | `████░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/css-writing-modes` | `31 / 111` | **`27.93%`** | `███░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:css/selectors` | `0 / 1` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:html/semantics/embedded-content` | `11 / 18` | **`61.11%`** | `██████░░░░` | PARTIAL |
| CSS Reftest (Extra) | `reftest-extra:html/semantics/forms` | `19 / 52` | **`36.54%`** | `████░░░░░░` | PARTIAL |
| SVG 2 Reftest | `svg:animations` | `20 / 20` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:as-image` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:coordinate-systems` | `28 / 28` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:embedded` | `33 / 33` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:extensibility` | `19 / 19` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:fonts` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:geometry` | `25 / 25` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:interact` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:layout` | `10 / 10` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:linking` | `71 / 71` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:painting` | `135 / 138` | **`97.83%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `svg:path` | `24 / 24` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:pservers` | `41 / 41` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:render` | `27 / 27` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:scripted` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:shapes` | `29 / 29` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:struct` | `57 / 57` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:styling` | `94 / 94` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `svg:text` | `84 / 88` | **`95.45%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `svg:top-level-document` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| SVG 2 Reftest | `wpt-svg-reftests (honest)` | `705 / 712` | **`99.02%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `wpt-svg-reftests (non-blank)` | `686 / 712` | **`96.35%`** | `██████████` | PARTIAL |
| SVG 2 Reftest | `wpt-svg-reftests (raw)` | `705 / 712` | **`99.02%`** | `██████████` | PARTIAL |
| Scripted Reftest | `wpt-scripted-reftests` | `843 / 1650` | **`51.09%`** | `█████░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:compat` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| Scripted Reftest | `scripted:css/css-align` | `2 / 3` | **`66.67%`** | `███████░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-anchor-position` | `37 / 99` | **`37.37%`** | `████░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-backgrounds` | `31 / 90` | **`34.44%`** | `███░░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-cascade` | `7 / 10` | **`70.00%`** | `███████░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-color` | `6 / 12` | **`50.00%`** | `█████░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-color-adjust` | `4 / 7` | **`57.14%`** | `██████░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-contain` | `106 / 130` | **`81.54%`** | `████████░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-display` | `25 / 33` | **`75.76%`** | `████████░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-flexbox` | `18 / 26` | **`69.23%`** | `███████░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-fonts` | `14 / 40` | **`35.00%`** | `████░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-grid` | `54 / 92` | **`58.70%`** | `██████░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-images` | `11 / 60` | **`18.33%`** | `██░░░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-logical` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| Scripted Reftest | `scripted:css/css-masking` | `40 / 113` | **`35.40%`** | `████░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-multicol` | `34 / 39` | **`87.18%`** | `█████████░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-overflow` | `58 / 152` | **`38.16%`** | `████░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-position` | `47 / 92` | **`51.09%`** | `█████░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-pseudo` | `65 / 153` | **`42.48%`** | `████░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-sizing` | `4 / 15` | **`26.67%`** | `███░░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-tables` | `19 / 19` | **`100.00%`** | `██████████` | PASS 100% |
| Scripted Reftest | `scripted:css/css-text` | `55 / 109` | **`50.46%`** | `█████░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-transforms` | `28 / 77` | **`36.36%`** | `████░░░░░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-values` | `8 / 10` | **`80.00%`** | `████████░░` | PARTIAL |
| Scripted Reftest | `scripted:css/css-writing-modes` | `21 / 23` | **`91.30%`** | `█████████░` | PARTIAL |
| Scripted Reftest | `scripted:css/selectors` | `74 / 95` | **`77.89%`** | `████████░░` | PARTIAL |
| Scripted Reftest | `scripted:dom` | `2 / 3` | **`66.67%`** | `███████░░░` | PARTIAL |
| Scripted Reftest | `scripted:html/semantics/embedded-content` | `21 / 37` | **`56.76%`** | `██████░░░░` | PARTIAL |
| Scripted Reftest | `scripted:html/semantics/forms` | `47 / 106` | **`44.34%`** | `████░░░░░░` | PARTIAL |
| WPT Crashtest | `wpt-crashtests` | `870 / 870` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-anchor-position` | `43 / 43` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-backgrounds` | `10 / 10` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-cascade` | `8 / 8` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-color` | `3 / 3` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-color-adjust` | `1 / 1` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-contain` | `71 / 71` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-display` | `3 / 3` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-flexbox` | `29 / 29` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-fonts` | `12 / 12` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-grid` | `49 / 49` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-images` | `8 / 8` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-masking` | `7 / 7` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-multicol` | `162 / 162` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-overflow` | `57 / 57` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-position` | `29 / 29` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-pseudo` | `24 / 24` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-sizing` | `8 / 8` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-tables` | `40 / 40` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-text` | `38 / 38` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-transforms` | `29 / 29` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-values` | `22 / 22` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/css-writing-modes` | `12 / 12` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:css/selectors` | `20 / 20` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:dom` | `48 / 48` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:html/semantics/embedded-content` | `26 / 26` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:html/semantics/forms` | `49 / 49` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:html/syntax/parsing` | `9 / 9` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Crashtest | `crashtest:svg` | `53 / 53` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `dom (files)` | `514 / 514` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `dom (subtests)` | `58072 / 58072` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `html (files)` | `65 / 66` | **`98.48%`** | `██████████` | PARTIAL |
| WPT Testharness | `html (subtests)` | `2821 / 2822` | **`99.96%`** | `██████████` | PARTIAL |
| WPT Testharness | `fetch (files)` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `fetch (subtests)` | `10 / 10` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `css (files)` | `3870 / 4408` | **`87.79%`** | `█████████░` | PARTIAL |
| WPT Testharness | `css (subtests)` | `113964 / 117474` | **`97.01%`** | `██████████` | PARTIAL |
| WPT Testharness | `url (files)` | `4 / 4` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `url (subtests)` | `1775 / 1775` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `compat (files)` | `13 / 13` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `compat (subtests)` | `114 / 114` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness | `html-embedded (files)` | `632 / 705` | **`89.65%`** | `█████████░` | PARTIAL |
| WPT Testharness | `html-embedded (subtests)` | `3440 / 3541` | **`97.15%`** | `██████████` | PARTIAL |
| WPT Testharness | `html-forms (files)` | `358 / 397` | **`90.18%`** | `█████████░` | PARTIAL |
| WPT Testharness | `html-forms (subtests)` | `4545 / 4605` | **`98.70%`** | `██████████` | PARTIAL |
| WPT Testharness | `svg (files)` | `519 / 597` | **`86.93%`** | `█████████░` | PARTIAL |
| WPT Testharness | `svg (subtests)` | `12327 / 12722` | **`96.90%`** | `██████████` | PARTIAL |
| WPT Testharness | `TOTAL (files)` | `5979 / 6708` | **`89.13%`** | `█████████░` | PARTIAL |
| WPT Testharness | `TOTAL (subtests)` | `197068 / 201135` | **`97.98%`** | `██████████` | PARTIAL |
| WPT Testharness (Extra) | `extra:dom (files)` | `68 / 157` | **`43.31%`** | `████░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:dom (subtests)` | `142 / 197` | **`72.08%`** | `███████░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:css (files)` | `41 / 194` | **`21.13%`** | `██░░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:css (subtests)` | `1185 / 1665` | **`71.17%`** | `███████░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:url (files)` | `2 / 2` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness (Extra) | `extra:url (subtests)` | `566 / 566` | **`100.00%`** | `██████████` | PASS 100% |
| WPT Testharness (Extra) | `extra:html-embedded (files)` | `7 / 46` | **`15.22%`** | `██░░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:html-embedded (subtests)` | `19 / 56` | **`33.93%`** | `███░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:html-forms (files)` | `15 / 137` | **`10.95%`** | `█░░░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:html-forms (subtests)` | `69 / 505` | **`13.66%`** | `█░░░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:svg (files)` | `58 / 235` | **`24.68%`** | `██░░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `extra:svg (subtests)` | `593 / 1319` | **`44.96%`** | `████░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `EXTRA TOTAL (files)` | `191 / 771` | **`24.77%`** | `██░░░░░░░░` | PARTIAL |
| WPT Testharness (Extra) | `EXTRA TOTAL (subtests)` | `2574 / 4308` | **`59.75%`** | `██████░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:dom (files)` | `22 / 77` | **`28.57%`** | `███░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:dom (subtests)` | `233 / 393` | **`59.29%`** | `██████░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:html (files)` | `0 / 1` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:html (subtests)` | `0 / 6` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:fetch (files)` | `0 / 24` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:fetch (subtests)` | `0 / 2` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:url (files)` | `20 / 29` | **`68.97%`** | `███████░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:url (subtests)` | `6085 / 6246` | **`97.42%`** | `██████████` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:compat (files)` | `0 / 1` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:compat (subtests)` | `4 / 5` | **`80.00%`** | `████████░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:html-embedded (files)` | `0 / 20` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:html-embedded (subtests)` | `6 / 39` | **`15.38%`** | `██░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:html-forms (files)` | `5 / 19` | **`26.32%`** | `███░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:html-forms (subtests)` | `50 / 268` | **`18.66%`** | `██░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:svg (files)` | `0 / 1` | **`0.00%`** | `░░░░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `jsgen:svg (subtests)` | `147 / 211` | **`69.67%`** | `███████░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `JS-GEN TOTAL (files)` | `47 / 172` | **`27.33%`** | `███░░░░░░░` | PARTIAL |
| WPT Testharness (JS-Gen) | `JS-GEN TOTAL (subtests)` | `6525 / 7170` | **`91.00%`** | `█████████░` | PARTIAL |

### Doğrulanmış Pinli WPT Upstream Kusurları (Spek Bozulmadan Şeffaf Raporlanır)

- `html/syntax/parsing/DOMContentLoaded-defer-task-order.tentative.html`: `tentative` test; WHATWG HTML §13.2.7 ile çelişen ertelenmiş görev sırası varsayımı (`norm` 64/64 = %100.0).
- `svg/painting/reftests/text-shadow-{01,02,03}.html`: Upstream WPT geometri kusuru (`01`: `x=20` vs `margin-left:21px` 1px kayma; `02`/`03`: `<rect x=22 y=8>` ile 15px Ahem 1px kontur iç sınırı arasında `0.5px` boşluk). Canlı Google Chrome 159'da dahi üçü birden başarısızdır (`diff_px=494/554/73`).
- `svg/text/reftests/text-inline-size-{005,006,007}.svg`: Paket içi `FreeSans.woff` ile 3. satırın gerçek genişliği kerning dahil `324.22px` (Chrome 159: `323.40px`) > `inline-size:320px`; spek gereği `Ut` alt satıra sarılmalıdır.
- `svg/text/reftests/text-inline-size-201.svg`: Upstream referans `201-ref.svg` 1. sütunda `!` karakterini eksik bırakır ve 4. sütunda testte olmayan `text-anchor:end` ekler (Gravity 2. ve 3. sütunda 0 piksel farkla eşleşir; Chrome 159: `diff_px=5758`).

## 2. İndirilen Tüm WPT Test Havuzu Envanteri

| WPT Yolu | Spesifikasyon | Gerçek Dünya Etkisi | Runner | Toplam | Havuz Payı | Reftest | Testharness | Diğer |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `html/syntax/parsing` | HTML §13.2 | Core parsing | BAGLI | `85` | `0.4%` | `0` | `66` | `19` |
| `html/semantics/embedded-content` | HTML §4.8 | wikipedia, sqlite (<img>, <picture>, srcset) | BAGLI | `869` | `4.0%` | `55` | `751` | `63` |
| `html/semantics/forms` | HTML §4.10 | rust, showcase (<select>, <input>, <button>) | BAGLI | `778` | `3.6%` | `159` | `534` | `85` |
| `url` | WHATWG URL | All navigation & subresource resolution | BAGLI | `6` | `0.0%` | `0` | `6` | `0` |
| `dom` | WHATWG DOM | wikipedia Appearance panel & JS DOM | BAGLI | `765` | `3.5%` | `5` | `671` | `89` |
| `fetch/api/cors` | WHATWG Fetch | Subresource & CORS semantics | BAGLI | `4` | `0.0%` | `0` | `4` | `0` |
| `compat` | WHATWG Compat | -webkit-* aliases (mdn, real-world CSS) | BAGLI | `48` | `0.2%` | `34` | `13` | `1` |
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
| **TOPLAM** | `34/34` suite | — | `100.0%` bağlı | **`21899`** | `100.0%` | **`12602`** | **`7491`** | **`1806`** |

## 3. Gerçek Dünya Piksel Kıyas Özeti (Gravity vs Chrome)

- **Referans:** `Google Chrome 159.0.8154.113`  |  **Viewport:** `1280x720`
- **Karşılaştırılan:** `10 / 10`  |  **Mean SSIM:** `0.9416`  |  **Median SSIM:** `0.9364`

| Site | Bant | SSIM | PSNR (dB) | Mismatch (tol) | MAE | G render | G load |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `wikipedia` | EXCELLENT | `0.9106` | `20.16` | `10.09%` | `5.20` | `1139.41 ms` | `2544 ms` |
| `python` | EXCELLENT | `0.9211` | `22.79` | `9.30%` | `3.45` | `193.68 ms` | `1989 ms` |
| `w3c` | EXCELLENT | `0.9298` | `20.30` | `9.65%` | `4.78` | `3.81 ms` | `2076 ms` |
| `sqlite` | EXCELLENT | `0.9316` | `17.46` | `9.28%` | `7.40` | `0.35 ms` | `2312 ms` |
| `rust` | EXCELLENT | `0.9339` | `19.85` | `5.70%` | `4.44` | `0.60 ms` | `1771 ms` |
| `cern` | EXCELLENT | `0.9390` | `19.39` | `2.73%` | `3.57` | `0.03 ms` | `270 ms` |
| `mdn` | EXCELLENT | `0.9526` | `23.73` | `6.01%` | `2.31` | `231.09 ms` | `2694 ms` |
| `lua` | EXCELLENT | `0.9602` | `23.01` | `16.76%` | `2.95` | `0.10 ms` | `670 ms` |
| `curl` | EXCELLENT | `0.9664` | `22.31` | `6.76%` | `3.29` | `3.71 ms` | `876 ms` |
| `example` | EXCELLENT | `0.9715` | `26.79` | `3.85%` | `1.72` | `0.07 ms` | `367 ms` |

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
| `2026-12-30 04:22` | `a3d1f8e` | `55076cd3` | Faz A-E (Master Plan) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 98.88% (98.88% raw) · th 62.02% (88.81% alt)` | `76.48%` (10/10) | `Δsvg +4.08% · Δth -7.41% · ΔSSIM +7.93%` |
| `2026-12-30 07:14` | `2baa681` | `55076cd3` | Visual Parity >= 85% SSIM | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 98.88% (98.88% raw) · th 61.31% (88.82% alt)` | `85.84%` (10/10) | `Δsvg -0.00% · Δth -0.71% · ΔSSIM +9.36%` |
| `2026-12-30 09:30` | `a23a480` | `55076cd3` | Visual Parity >= 90% SSIM (90.52% Mean SSIM) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 98.88% (98.88% raw) · th 61.29% (88.82% alt)` | `90.52%` (10/10) | `Δsvg -0.00% · Δth -0.02% · ΔSSIM +4.68%` |
| `2026-12-30 10:56` | `35b6f69` | `55076cd3` | SVG 2 analytic rect-clip, vertical orientation & UAX #9 bidi (705/712) | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 99.02% (99.02% raw) · th 61.20% (88.81% alt)` | `90.52%` (10/10) | `Δsvg +0.14% · Δth -0.09% · ΔSSIM -0.00%` |
| `2026-12-31 00:14` | `f3a36c6` | `55076cd3` | Parallel Master Plan Wave 2 | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 99.02% (99.02% raw) · th 83.51% (97.04% alt)` | `94.23%` (10/10) | `Δsvg -0.00% · Δth +22.31% · ΔSSIM +3.71%` |
| `2026-12-31 23:36` | `825e206` | `55076cd3` | 10-Track Rapid Sprint | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 99.02% (99.02% raw) · th 89.16% (97.98% alt)` | `94.16%` (10/10) | `Δsvg -0.00% · Δth +5.65% · ΔSSIM -0.07%` |
| `2027-01-01 01:14` | `a984222` | `55076cd3` | Live Chrome Regression Fix | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 99.02% (99.02% raw) · th 89.13% (98.01% alt)` | `94.16%` (10/10) | `Δsvg -0.00% · Δth -0.03% · ΔSSIM +0.00%` |
| `2027-01-01 01:50` | `6a4e261` | `55076cd3` | Tier 1: DOM & CSS Color-Adjust 100% | `34/34` (21899 dosya) | `core 100.00% · reftest 100.00% · svg 99.02% (99.02% raw) · th 89.13% (97.98% alt)` | `94.16%` (10/10) | `Δsvg -0.00% · Δth +0.00% · ΔSSIM +0.00%` |
<!-- HISTORY:END -->

## 5. Güncelleme Komutları

```powershell
# Sadece eksik WPT suitelerini indir (mevcut pinli WPT commit korunur):
python scripts\fetch_specs.py --wpt-only

# Conformance + WPT envanteri + görsel SSIM özetini docs/SPEC_PROGRESS.md içine kaydet:
python scripts\update_spec_progress.py --run-conformance --jobs 28 --label "Faz X"
```
