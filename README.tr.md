# Gravity

[English](README.md)

**Gravity**, **MIT** lisanslı, bağımsız ve gömülebilir bir web render'lama motoru kütüphanesidir. Çekirdek **C++23** ile yazılmıştır; sıfır harici bağımlılıklı **saf C11 ABI** (`include/gravity/*.h`) ve sıfır maliyetli **C++23 RAII sarmalayıcısı** (`include/gravity/gravity.hpp`) sunar.

Doğrudan bir işletim sistemi veya platform bağımlılığı yoktur. Bellek ayırıcı, ağ/fetch, font metrikleri, çizim yüzeyi ve betik çalışma zamanı gibi hizmetler birbirinden ayrık port arayüzleri (Dependency Inversion) üzerinden dışarıdan enjekte edilir. Bu sayede masaüstü uygulamalarına, CLI araçlarına ve özel işletim sistemlerine kolayca gömülebilir.

## Öne Çıkan Özellikler

- **Standart odaklı çekirdek:** HTML tokenizer & tree builder, Encoding, DOM, URL/IDNA, Fetch, CSS cascade/selectors/values, Flexbox, Grid, Table, Position ve SVG 2 vektör rasterizer.
- **Kolay kullanım:** C/FFI için kararlı `extern "C"` arayüzü ve C++23 için RAII sarmalayıcısı (`Gravity::gravity_engine`, `Gravity::gravity_codecs`, `Gravity::gravity_adapters`).
- **Modüler codec ve script desteği:** İsteğe bağlı yerleşik görsel/font codec'leri (`GRAVITY_ENABLE_BUILTIN_CODECS`), CJK karakter kodlamaları (`GRAVITY_ENABLE_CJK_ENCODINGS`) ve QuickJS desteği (`GRAVITY_ENABLE_QUICKJS`).
- **Güvenlik ve performans:** Arena/slab bellek modeli ve 32-bit `NodeId` indisleri, taşma korumalı aritmetik, özyinelemesiz iteratif algoritmalar ve yapılandırılabilir kaynak bütçeleri.

## Güncel Uyumluluk Özeti

Canlı ilerleme panosu için [docs/SPEC_PROGRESS.md](docs/SPEC_PROGRESS.md) dosyasına bakın.

- Çekirdek (HTML Tokenizer + Tree + URL/IDNA): `31.888 / 31.888` (`%100.00`)
- CSS Layout WPT Reftest (tam havuz): `1.330 / 1.330` (`%100.00`)
- SVG 2 WPT Reftest: `570 / 712` (`%80.06`, non-blank `470 / 712` = `%66.01`)

## Derleme ve Test

**Windows (MSVC + Ninja, 28 paralel işçi):**

```bat
scripts\build_and_test.bat
```

**Linux Sanitizer ve Fuzzing (Docker):**

```bat
scripts\run_docker_sanitize.bat
```

**CMake Kurulum:**

```bat
cmake --install build\windows-RelWithDebInfo --prefix <kurulum-dizini>
```

## Lisans

**MIT Lisansı** ile lisanslanmıştır.
