# Gravity Web Engine — Project Rules & Environment Memory

## Tespit Edilen Mevcut Durum ve Ortam Gerçeği
- **Workspace:** `c:\Users\Samet\AiProjects\Gravity` (bağımsız web browser motoru projesi).
- **Host İşletim Sistemi:** Windows (PowerShell 5.1 varsayılan kabuk; `&&` yerine `;` kullan).
- **Kurulu Derleyici & Build Araçları (Doğrulandı):**
  - Visual Studio 18 Community — MSVC `14.51.36231` (`cl.exe` x64), ortam başlatıcı: `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat`
  - `CMake`, `Ninja`, `CTest` (VS18 CMake paketinden)
  - `Python 3.14` (`python`)
  - `Git`, `Docker`, `Node.js`, `.NET`
  - `rustc` / `cargo` / `zig` kurulu değildir; native MSVC + CMake + Ninja ana yerel araç zinciridir.
- **CPU Çekirdek Sayısı:** `28` mantıksal işlemci (`ProcessorCount = 28`). Tüm build ve test komutları 28 paralel işçi ile koşulmalıdır.

## Mimari İlkeler (Sıfır Taviz)
1. **Strict `evrenOS` İzolasyonu:** `evrenOS` dizinine asla ekleme veya düzenleme yapma; Gravity içinde hiçbir `evrenOS` başlığı, sembolü, sistem çağrısı veya doğrudan bağımlılığı bulunamaz. Platform hizmetleri (allocator, transport/fetch, font metrikleri, render yüzeyi, script runtime) yalnızca Dependency Inversion (vtable/port arayüzleri) ile dışarıdan enjekte edilir.
2. **Dil & ABI:** Çekirdek implementasyonu **C++23**; dışa açık tüm kütüphane yüzeyi sıfır harici bağımlılıklı **saf C11 (`extern "C"`) ABI** (`include/gravity/*.h`) ve sıfır maliyetli **C++23 RAII header sarmalayıcısı** (`include/gravity/gravity.hpp`) sunar.
3. **Magic Number Yasağı:** Hiçbir yerde çıplak sayısal sabit kullanılmaz. Spesifikasyon sabitleri `include/gravity/core/spec_constants.h` içinde kaynak madde referansıyla adlandırılır; yapılandırma/kapasite sınırları `Config` / `Limits` yapılarında tanımlanır.
4. **Matematik & Performans + Güvenlik:**
   - WHATWG §13.2.5 tokenizer formal FST + `entities.json` tabanlı statik deterministik prefix trie ($O(L)$).
   - Gözlemsel eşdeğerliği koruyan AVX2/SSE2 + taşınabilir SWAR SIMD hızlı yolları (diferansiyel testlerle doğrulanır).
   - Arena/Slab bellek modeli ve 32-bit `NodeId` indisleri (UAF yok, toplu imha $O(B)$).
   - Taşma korumalı boyut/kod-noktası aritmetiği, sıfır özyineleme (açık iteratif yığın), yapılandırılabilir DoS/derinlik/bellek bütçeleri.
5. **Spesifikasyon Kaynağı Sadakati:** HTML (`html.spec.whatwg.org`), Encoding (`encoding.spec.whatwg.org`), DOM (`dom.spec.whatwg.org`), URL (`url.spec.whatwg.org`), Fetch (`fetch.spec.whatwg.org`) ve CSSWG (`drafts.csswg.org`) standartları gerçek kaynak ve resmi conformance test paketleri (`html5lib-tests`, `WPT`) ile doğrulanır.

## Build ve Doğrulama Komutları
- **Windows (MSVC + Ninja + 28 Çekirdek):** `scripts\build_and_test.bat`
- **Linux Sanitizer & Fuzzing (Docker BuildKit, `--cpus=28`):** `scripts\run_docker_sanitize.bat`
- **Modüler CMake Seçenekleri:**
  - `GRAVITY_ENABLE_CJK_ENCODINGS=ON` (Shift_JIS, EUC-JP, ISO-2022-JP, EUC-KR, Big5, GBK/GB18030)
  - `GRAVITY_ENABLE_BUILTIN_CODECS=ON` (`gravity_codecs`: PNG/GIF/JPEG/SVG/TTF behind `GravityImageDecoderPort` / `GravityGlyphPort` / `GravityTextPort`)
  - `GRAVITY_BUILD_BENCHMARKS=ON` (`gravity_bench`), `GRAVITY_ENABLE_FUZZ=OFF` (`gravity_fuzz_*`, Clang `libFuzzer`), `gravity_adapters` (OS-nötr referans portlar)
  - CMake Paket Kurulumu: `cmake --install <build> --prefix <prefix>` (`Gravity::gravity_engine`, `Gravity::gravity_codecs`, `Gravity::gravity_adapters`)
- Uyarı politikası: MSVC `/W4 /WX`, Clang/GCC `-Wall -Wextra -Werror -Wpedantic`.
