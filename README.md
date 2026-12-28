<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/banner-dark.webp">
    <source media="(prefers-color-scheme: light)" srcset="docs/assets/banner-light.webp">
    <img alt="breezly-translate — Engine-agnostic C++20 / C11 translation pipeline" src="docs/assets/banner-dark.webp" width="100%">
  </picture>

<p align="center">
  <a href="https://github.com/tomasmaciej/breezly-translate/actions/workflows/ci.yml">
    <img src="https://github.com/tomasmaciej/breezly-translate/actions/workflows/ci.yml/badge.svg?branch=main" alt="CI">
  </a>
  <a href="https://github.com/tomasmaciej/breezly-translate/releases">
    <img src="https://img.shields.io/github/v/release/tomasmaciej/breezly-translate?include_prereleases&sort=semver&label=release&color=0d9488" alt="Release">
  </a>
  <a href="LICENSE">
    <img src="https://img.shields.io/badge/license-Apache--2.0-2563eb" alt="License: Apache-2.0">
  </a>
</p>
</p>

# breezly-translate

Engine-agnostic C++20 / C11 translation pipeline built for games, desktop apps, and mobile clients
that need deterministic resource management, safe cancellation, and consistent text protection
across different translation backends.

## Key Features

- **Engine-agnostic core (`Breezly::Core`):** no mandatory third-party dependencies — plug in
  Mozilla Bergamot on desktop, Google ML Kit on Android/iOS, or your own native/HTTP backend.
- **Game & UI text pipeline:** placeholder protection (`{hero}`, `%s`, URLs, HTML tags, inline
  code), Trie-accelerated glossary enforcement, automatic script/trigram language detection,
  bounded LRU translation cache, sessions, and sentence-buffered streaming.
- **Pluggable model lifecycle (`IModelProvider`):** separates translation logic from memory
  budgeting, eviction, and concurrency policy; models unload deterministically when leases drop.
- **C11 ABI (`Breezly::C`):** opaque handles, explicit cleanup, and custom C engine callbacks for
  FFI from Rust, Swift, C#, Godot, Unity, or Unreal.

## Quick Start

Requires CMake >= 3.24, Ninja, and a C++20 compiler (GCC 12+, Clang 16+, AppleClang 15+, or MSVC
19.36+).

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

To build with examples (`breezly_budgeted_provider_example`, `breezly_bergamot_cli`):

```bash
cmake -B build/examples -G Ninja -DBREEZLY_BUILD_EXAMPLES=ON
cmake --build build/examples
./build/examples/breezly_budgeted_provider_example
```

## Minimal C++20 Example

```cpp
#include <iostream>
#include <memory>

#include "breezly/cache/translation_cache.hpp"
#include "breezly/translator.hpp"

// Plug in BergamotEngine, MlKitEngine, or any custom ITranslationEngine:
std::shared_ptr<breezly::ITranslationEngine> engine = /* ... */;
auto cache = std::make_shared<breezly::TranslationCache>();
breezly::Translator translator(engine, breezly::TranslatorConfig{}, {}, cache);

auto glossary = std::make_shared<breezly::Glossary>(breezly::LanguagePair{"en", "pl"});
(void)glossary->add_rule("HP", "PŻ");

breezly::TranslationOptions opts;
opts.glossary = glossary;
opts.placeholder_protection = breezly::PlaceholderProtectionOptions{};

auto res = translator.translate({"Player {hero} restored 50 HP!", {"en", "pl"}, opts});
if (res) {
    std::cout << res.value().text << '\n';
}
```

## Optional Backends & Dependency Footprint

| Target | Dependencies | Intended Platform |
| :--- | :--- | :--- |
| `Breezly::Core` | C++20 stdlib + `Threads` | All platforms |
| `Breezly::C` | `Breezly::Core` | All platforms (C11 ABI) |
| `Breezly::Bergamot` | Optional Mozilla Bergamot SDK (Marian NMT, SentencePiece, PCRE2, BLAS/OpenBLAS/Accelerate) | Desktop (Linux, macOS, Windows) |
| `Breezly::MlKit` | Optional Android JNI/Kotlin or iOS Obj-C++/Swift bridge + Google ML Kit SDK | Mobile (Android, iOS) |

## Documentation

- [Architecture, Build & Testing](docs/ARCHITECTURE.md) — CMake targets, presets, error model, sanitizers, fuzzing, and benchmarks.
- [Translation Pipeline](docs/PIPELINE.md) — language detection, placeholders, glossaries, LRU cache, sessions, and streaming.
- [Model Providers & Memory Control](docs/PROVIDERS.md) — `IModelProvider`, `ModelLease`, memory hints, and multi-slot LRU example.
- [C11 ABI Guide](docs/C_API.md) — `bindings/c/breezly.h` lifecycle, custom C engines, and concurrency rules.
- [Mozilla Bergamot Backend](docs/BERGAMOT.md) — offline desktop NMT setup, BLAS requirements, CLI, and third-party notices.
- [Google ML Kit Mobile Bridges](docs/MLKIT.md) — Android JNI/Kotlin and iOS Objective-C++/Swift integration.
- [Changelog](CHANGELOG.md) — release history and versioning.

## License

This repository is licensed under the terms in [`LICENSE`](LICENSE). Optional third-party backends
(Mozilla Bergamot SDK, Firefox Translations models, OpenBLAS, and Google ML Kit) are not bundled in
this repository; see [`docs/BERGAMOT.md`](docs/BERGAMOT.md) and [`docs/MLKIT.md`](docs/MLKIT.md)
for third-party distribution notices when shipping binaries that link them.
