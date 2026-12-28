# Changelog

All notable changes to `breezly-translate` are documented in this file.
This project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.2.0] - 2026-12-28

### Added

- **Google ML Kit concurrency, cooperative cancellation & single-pass output:**
  - Per-model concurrent load locking (`loading_models_`) in `MlKitEngine::load_model()`, allowing
    unrelated language pairs to download/load in parallel while serializing identical pairs.
  - Cooperative `std::stop_token` cancellation propagated across `MlKitCancelToken` through the
    C bridge, Android JNI/Kotlin bridge (`ensureDownloadedCancellable`, `translateUtf8Cancellable`,
    `cancelOperation`), and iOS Objective-C++ bridge.
  - Optional single-pass `MlKitOutputSink` (`translate_to_sink`) callback in `MlKitCBridgeVtable`,
    wired into the Android JNI and iOS Objective-C++ bridges to eliminate double NMT inference when
    translated output exceeds initial buffer estimates.
- **Native Bergamot in-flight concurrency guard:**
  - Bounded `InFlightLimiter` in `NativeBergamotSession` (capped to `cpu_threads`) preventing
    unbounded queuing of orphaned background requests after `std::stop_token` cancellation.
- **libFuzzer harnesses & regression corpora:**
  - Seven Clang `libFuzzer` + ASan/UBSan targets (`fuzz_utf8`, `fuzz_model_manifest`,
    `fuzz_placeholder_protector`, `fuzz_glossary`, `fuzz_sentence_buffer`,
    `fuzz_language_detector`, `fuzz_pipeline_combined`) with curated regression corpora,
    dictionaries (`fuzz/dict/`), and a `fuzz` preset in `CMakePresets.json`.
- **CI static analysis, mobile compile-checks & supply-chain hardening:**
  - Added `.clang-tidy` configuration and a dedicated `clang-tidy` CI job.
  - Added CI compile-checks for `BreezlyMlKitBridge.kt` (plus `javap` JNI signature verification)
    and `mlkit_ios_bridge.mm` against minimal SDK stubs under `ci/stubs/`.
  - Pinned all GitHub Actions workflow references and `scripts/setup_bergamot.sh`'s default
    Bergamot SDK commit to 40-character hex SHAs with automated CI verification, plus automated
    `CMakeLists.txt` ↔ `bindings/c/breezly.h` version consistency checks.

### Changed & Fixed

- **Language detection (`HeuristicLanguageDetector` & `"auto"` pipeline):**
  - Calibrated shared-script confidence (Cyrillic, Arabic, Devanagari) and unsupported scripts
    (e.g. Georgian, Armenian, Bengali, unsupported Latin languages) so unsupported languages and
    single isolated non-Latin characters report `is_reliable = false`.
  - Normalized regional variant ties (e.g. `en-US` vs `en-GB`) to keep combined candidate
    confidence `<= 1.0` and flag ties as unreliable; made Cyrillic scoring word-order invariant;
    added on-the-fly Unicode NFD combining-mark composition (including stacked Vietnamese marks)
    and halfwidth Katakana / Han Ext-B+ recognition.
  - Automatic source detection (`source = "auto"`) now strips protected placeholders (HTML tags,
    URLs, identifiers, inline code) from the temporary detection sample so markup does not bias
    detection.
- **Text protection, glossary, caching & segmentation:**
  - Switched combined glossary + placeholder restoration in `run_pipeline()` to a single pass so
    restored glossary target terms cannot synthesize colliding placeholder tokens, and reserved
    `<prefix><digits>` occurrences independently of trailing `__`.
  - Added canonical `token_signature` to `TranslationCacheKey` so shared caches never collide across
    different placeholder/glossary masking configurations, and made cache writes best-effort on OOM.
  - Indexed `PlaceholderProtector::custom_literals` in a flat `CustomLiteralTrie` and `Glossary`
    `skip_tokens` in a flat `SkipTokenTrie` for guaranteed linear-time processing; capped HTML
    attribute scanning to linear time; stopped URL matching on CJK/Kana/Hangul characters, Unicode
    whitespace/quotes, and balanced IPv6 brackets; aligned symmetric Unicode word boundaries across
    `PlaceholderProtector` and `Glossary` while excluding script punctuation.
  - Prioritized case-sensitive `Glossary` rules over case-insensitive rules at identical trie nodes
    regardless of multi-byte folding byte lengths, extended case folding for Greek (including final
    sigma `ς` → `σ`), Romanian, and Vietnamese, and added UTF-8 validation for `skip_tokens`.
  - Grouped consecutive CJK terminators (`！！`, `！？`), kept `»` and `》` attached as closing
    punctuation, and extended lowercase detection after ellipses in `DefaultSentenceSegmenter`.
- **Engines, bridges, packaging & scripts:**
  - Fixed `MlKitEngine::load_model()` rehash iterator invalidation, wrapped `resolve_model()` and
    `load_model()` completely in exception boundaries, normalized 4-letter ISO 15924 scripts to
    Title-Case and legacy ISO 639-1 aliases (`iw`/`in`/`ji`) consistently across C++/Android/iOS,
    prevented `zh-Hant` downgrade in Android `BreezlyMlKitBridge.kt`, and ensured `close()` wakes
    all waiting calls including `opId == 0L`.
  - Hardened `ModelManifest` (UTF-8 BOM stripping, explicit `..` segment and empty CSV rejection),
    enforced strong validation before mutation in `LanguageRegistry::register_pair()`, checked
    cancellation before evicting resident models in `StandaloneModelProvider`, and restricted
    `BREEZLY_INSTALL` engine headers to enabled engines and bridges.
  - Hardened `scripts/setup_bergamot.sh` with an HTTPS-only redirect opener, mandatory SHA-256
    digest verification (`--allow-unverified-sha` opt-in), INI field sanitization, UTF-8 BOM
    manifest merging, and lowercase `--commit` SHA handling.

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
