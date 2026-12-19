# Gravity

[Türkçe](README.tr.md)

**Gravity** is an MIT-licensed, standalone, embeddable web rendering engine library written in **C++23** with a zero-dependency **C11 ABI** (`include/gravity/*.h`) and a zero-cost **C++23 RAII wrapper** (`include/gravity/gravity.hpp`).

It has no direct OS or platform dependencies. Allocator, networking/fetch, fonts, raster surfaces, and scripting are injected through decoupled port interfaces (Dependency Inversion), making it easy to embed in desktop apps, CLIs, tools, or custom operating systems.

## Highlights

- **Standards-focused core:** HTML tokenizer & tree builder, Encoding, DOM, URL/IDNA, Fetch, CSS cascade/selectors/values, Flexbox, Grid, Table, Position, and SVG 2 vector rasterization.
- **Easy integration:** Stable `extern "C"` ABI for C/FFI consumers and header-only C++23 RAII helpers (`Gravity::gravity_engine`, `Gravity::gravity_codecs`, `Gravity::gravity_adapters`).
- **Modular codecs & scripting:** Optional built-in image/font codecs (`GRAVITY_ENABLE_BUILTIN_CODECS`), CJK encodings (`GRAVITY_ENABLE_CJK_ENCODINGS`), and QuickJS scripting (`GRAVITY_ENABLE_QUICKJS`).
- **Memory & security design:** Arena/slab allocation with 32-bit `NodeId` handles, overflow-checked arithmetic, iterative traversal (no recursion), and configurable resource budgets.

## Current Conformance Snapshot

See [docs/SPEC_PROGRESS.md](docs/SPEC_PROGRESS.md) for the live dashboard.

- Core (HTML Tokenizer + Tree + URL/IDNA): `31,888 / 31,888` (`100.00%`)
- CSS Layout WPT Reftests (full pool): `1,330 / 1,330` (`100.00%`)
- SVG 2 WPT Reftests: `570 / 712` (`80.06%`, non-blank `470 / 712` = `66.01%`)

## Build & Test

**Windows (MSVC + Ninja, 28 parallel jobs):**

```bat
scripts\build_and_test.bat
```

**Linux Sanitizers & Fuzzing (Docker):**

```bat
scripts\run_docker_sanitize.bat
```

**CMake Install:**

```bat
cmake --install build\windows-RelWithDebInfo --prefix <install-prefix>
```

## License

Licensed under the **MIT License**.
