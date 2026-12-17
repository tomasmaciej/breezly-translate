# Changelog

All notable changes to `breezly-translate` are documented in this file.
This project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-12-17

Initial public release of `breezly-translate` (Apache-2.0).

### Added

- **Engine-agnostic C++20 Core (`Breezly::Core`):**
  - `Translator`, `TranslationSession`, `TranslationStream`, and `SentenceBuffer` with UTF-8
    validation, pre-allocation `max_input_bytes` checks, cooperative `std::stop_token`
    cancellation, and `Result<T>` error handling.
  - Linear-time placeholder protection (`{hero}`, `{0}`, `{{count}}`, `%s`, `%1$d`, `NPC_001`,
    URLs, HTML tags, inline code, `custom_literals`) and folded-Unicode Trie `Glossary` matching
    with corruption detection and skip-token boundary isolation.
  - Built-in Unicode script + Latin trigram language detector (`"auto"` source support) and
    BCP-47 `LanguageRegistry` normalization/aliasing.
  - Thread-safe bounded LRU `TranslationCache` (accounting for structural entry overhead) and
    `StandaloneModelProvider` default single-slot model lifecycle manager.
- **C11 ABI (`Breezly::C` & `Breezly::CShared`):**
  - Flat C11 header (`bindings/c/breezly.h`) exposing 40 `bt_*` functions with `struct_size`
    versioning on extensible input structs and `text_len` on results (preserving embedded NUL bytes
    in valid UTF-8).
  - Optional shared library build (`-DBREEZLY_BUILD_SHARED=ON`, `SOVERSION 0`) with strict ELF
    (`--version-script`), Mach-O (`-exported_symbols_list`), and Windows DLL symbol isolation.
- **Optional Translation Backends:**
  - **Mozilla Bergamot (`Breezly::Bergamot`):** hardened `ModelManifest` INI parser (path-traversal
    and symlink escape protection, duplicate-key and control-char rejection), UTF-8 Marian config
    builder with `allow_external_config_file` security opt-in, native SDK runtime
    (`-DBREEZLY_BERGAMOT_SDK_DIR=...`), BLAS linkage guard, hardened `scripts/setup_bergamot.sh`,
    and `examples/bergamot_cli.cpp`.
  - **Google ML Kit (`Breezly::MlKit`):** platform-independent `IMlKitPlatformBridge` /
    `MlKitCBridgeVtable` adapter plus hardened reference Android JNI/Kotlin (`thread_local` JNI
    attach, in-flight deletion guard) and iOS Objective-C++/Swift (ARC-safe completion blocks,
    exception boundaries, timeout-safe download tracking) bridges under `engines/mlkit/platforms/`.
- **Packaging, Examples, Documentation & CI:**
  - CMake `install()` rules (excluding internal headers), `BreezlyConfig.cmake`
    (`SameMinorVersion` compatibility during `0.x`), `BREEZLY_BUILD_TESTS`, and relocatable
    `breezly_c.pc` (`pkg-config`) for Linux, macOS, and Windows.
  - Dependency-free multi-slot LRU `IModelProvider` reference example
    (`examples/budgeted_provider_example.cpp`).
  - Modular documentation (`README.md`, `docs/ARCHITECTURE.md`, `docs/PIPELINE.md`,
    `docs/PROVIDERS.md`, `docs/C_API.md`, `docs/BERGAMOT.md`, `docs/MLKIT.md`) and GitHub Actions
    CI across Linux (GCC/Clang/ASan/UBSan/TSan/JNI/Packaging), macOS, and Windows.
