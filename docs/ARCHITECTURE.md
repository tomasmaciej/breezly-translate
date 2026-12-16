# Architecture, Build & Testing

[← Back to README](../README.md)

## Module Layout

| CMake Target | Directory | Role |
| :--- | :--- | :--- |
| `Breezly::Core` | `src/breezly/` | Pipeline, sessions, streaming, glossary, placeholders, cache, language tags & detection, `StandaloneModelProvider` |
| `Breezly::EngineCommon` | `engines/common/` | Shared `ModelManifest` INI parser and path-traversal/symlink artifact validation |
| `Breezly::Bergamot` | `engines/bergamot/` | Mozilla Bergamot adapter + optional native SDK runtime (`-DBREEZLY_BERGAMOT_SDK_DIR=...`) |
| `Breezly::MlKit` | `engines/mlkit/` | Google ML Kit adapter (`IMlKitPlatformBridge` / `MlKitCBridgeVtable`) + Android/iOS bridges |
| `Breezly::C` | `bindings/c/` | C11 ABI wrapper (`breezly.h`) over `Breezly::Core` |

## Error Handling & Thread Safety

- **No exceptions across public APIs:** fallible operations return `breezly::Result<T>` carrying
  `TranslationError { code, message, engine_id }`.
- **Cooperative cancellation:** `translate()`, `create_stream()` push/finish, and
  `IModelProvider::acquire()` accept `std::stop_token` and map stops to
  `TranslationErrorCode::cancelled`.
- **Concurrency:** `Translator`, `TranslationSession`, `TranslationCache`, and `IModelProvider`
  are safe for concurrent use across threads. `TranslationStream` and mutable `Glossary` building
  are single-threaded (sessions and streams snapshot glossary rules at creation time).

## CMake Options & Presets

| Option | Default | Effect |
| :--- | :---: | :--- |
| `BREEZLY_BUILD_C_API` | `ON` | Build `Breezly::C` (`bindings/c/breezly.h`) |
| `BREEZLY_BUILD_BERGAMOT_ENGINE` | `ON` | Build `Breezly::Bergamot` adapter |
| `BREEZLY_BERGAMOT_SDK_DIR` | `""` | Path to cloned `browsermt/bergamot-translator` for native inference |
| `BREEZLY_BUILD_MLKIT_ENGINE` | `ON` | Build `Breezly::MlKit` adapter |
| `BREEZLY_MLKIT_ANDROID_JNI` | `ON` on Android | Compile Android JNI bridge into `Breezly::MlKit` |
| `BREEZLY_MLKIT_IOS_OBJCXX` | `OFF` | Compile iOS ARC Objective-C++ bridge into `Breezly::MlKit` |
| `BREEZLY_BUILD_EXAMPLES` | `OFF` | Build example binaries (`breezly_budgeted_provider_example`, `breezly_bergamot_cli`) |
| `BREEZLY_BUILD_BENCHMARKS` | `OFF` | Build microbenchmark suite (`breezly_benchmarks`) |
| `BREEZLY_ENABLE_SANITIZERS` | `OFF` | Enable ASan + UBSan (mutually exclusive with TSan) |
| `BREEZLY_ENABLE_TSAN` | `OFF` | Enable ThreadSanitizer |

### Built-in Presets (`CMakePresets.json`)

```bash
# Debug / Release / ASan+UBSan / TSan
cmake --preset debug && cmake --build --preset debug && ctest --preset debug --output-on-failure
cmake --preset sanitizers && cmake --build --preset sanitizers && ctest --preset sanitizers --output-on-failure
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan --output-on-failure

# Microbenchmarks
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/breezly_benchmarks

# Formatting (requires clang-format >= 16)
cmake --build --preset debug --target format
cmake --build --preset debug --target format-check
```
