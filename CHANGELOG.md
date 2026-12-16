# Changelog

All notable changes to `breezly-translate` are documented in this file.
This project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-12-16

Initial public release of `breezly-translate` (Apache-2.0).

### Added

- **Engine-agnostic C++20 Core (`Breezly::Core`):**
  - `Translator`, `TranslationSession`, `TranslationStream`, and `SentenceBuffer` with UTF-8
    validation, cooperative `std::stop_token` cancellation, and `Result<T>` error handling.
  - Placeholder protection (`{hero}`, printf/format tokens, URLs, HTML tags, inline code) and
    Trie-accelerated `Glossary` matching with corruption detection on restoration.
  - Built-in Unicode script + Latin trigram language detector (`"auto"` source support) and
    BCP-47 `LanguageRegistry` normalization/aliasing.
  - Thread-safe bounded LRU `TranslationCache` and `StandaloneModelProvider` default single-slot
    model lifecycle manager.
- **C11 ABI (`Breezly::C` & `Breezly::CShared`):**
  - Flat C11 header (`bindings/c/breezly.h`) exposing 40 `bt_*` functions for custom engines,
    glossaries, placeholders, caching, sessions, streaming, language detection, and cancellation.
  - Optional shared library build (`-DBREEZLY_BUILD_SHARED=ON`, `SOVERSION 0`) with strict ELF
    (`--version-script`), Mach-O (`-exported_symbols_list`), and Windows DLL symbol isolation.
- **Optional Translation Backends:**
  - **Mozilla Bergamot (`Breezly::Bergamot`):** `ModelManifest` INI parser with path-traversal and
    symlink escape protection, Marian config builder, native SDK runtime
    (`-DBREEZLY_BERGAMOT_SDK_DIR=...`), BLAS linkage guard, `scripts/setup_bergamot.sh`, and
    `examples/bergamot_cli.cpp`.
  - **Google ML Kit (`Breezly::MlKit`):** platform-independent `IMlKitPlatformBridge` /
    `MlKitCBridgeVtable` adapter plus reference Android JNI/Kotlin and iOS Objective-C++/Swift
    mobile bridges under `engines/mlkit/platforms/`.
- **Packaging, Examples, Documentation & CI:**
  - CMake `install()` rules, `BreezlyConfig.cmake` (`find_package(Breezly CONFIG REQUIRED)`), and
    relocatable `breezly_c.pc` (`pkg-config`).
  - Dependency-free multi-slot LRU `IModelProvider` reference example
    (`examples/budgeted_provider_example.cpp`).
  - Modular documentation (`README.md`, `docs/ARCHITECTURE.md`, `docs/PIPELINE.md`,
    `docs/PROVIDERS.md`, `docs/C_API.md`, `docs/BERGAMOT.md`, `docs/MLKIT.md`) and GitHub Actions
    CI across Linux (GCC/Clang/ASan/UBSan/TSan/JNI/Packaging), macOS, and Windows.
