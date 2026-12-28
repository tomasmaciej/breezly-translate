# Mozilla Bergamot Native SDK Integration

`Breezly::Core` is an engine-agnostic C++20 translation pipeline without mandatory third-party
dependencies. Enabling the optional **native Mozilla Bergamot** backend
(`-DBREEZLY_BERGAMOT_SDK_DIR=<path>`) pulls in a full local CPU NMT stack (Marian NMT,
SentencePiece, IntGemm/Ruy, `ssplit-cpp`, PCRE2, and a BLAS library such as OpenBLAS, MKL, or Apple
Accelerate) isolated inside the `Breezly::Bergamot` target.

## 1. System Prerequisites

Marian NMT requires a BLAS library (`sgemm`) on Linux/Windows for float32 attention layers even when
running int8-quantized (`intgemm`) models. On macOS, Apple Accelerate is used automatically.

### Fedora
```bash
sudo dnf install -y git cmake ninja-build gcc-c++ pcre2-devel openblas-devel blas-devel python3
```

### Ubuntu / Debian
```bash
sudo apt-get update && sudo apt-get install -y \
    git cmake ninja-build g++ libpcre2-dev libopenblas-dev python3
```

### macOS (Homebrew)
```bash
brew install cmake ninja pcre2
```

## 2. Clone Bergamot SDK and Download Models

Run the helper script to clone `browsermt/bergamot-translator` (at its pinned commit SHA, with
submodules) into `third_party/bergamot-translator`, download official `en-pl` and `pl-en` models
from Mozilla's Google Cloud Storage translations registry (`models.json`), and generate
`models/manifest.ini`:

```bash
./scripts/setup_bergamot.sh --all
```

To fetch additional language pairs, choose a specific architecture (`base-memory`, `base`, `tiny`),
or override the SDK commit:
```bash
./scripts/setup_bergamot.sh --models en-pl pl-en en-de de-en
./scripts/setup_bergamot.sh --models en-de --arch tiny
./scripts/setup_bergamot.sh --sdk --commit <40-char-sha>
```

*(Running `--models` incrementally merges new pairs into `models/manifest.ini` — including files
with a UTF-8 BOM — enforces HTTPS-only downloads and redirects, verifies SHA-256 digests by default,
and caps gzip decompression size.)*

> **Git hygiene:** keep `third_party/` and `models/` in `.gitignore` so upstream SDK sources and
> model weights are never committed to the Breezly repository.

## 3. Configure, Build, and Test

```bash
cmake --preset bergamot-native
cmake --build --preset bergamot-native
ctest --preset bergamot-native --output-on-failure
```

*(CMake will fail fast at configure time if no BLAS/MKL/Accelerate/Ruy backend is detected.)*

## 4. Run Live Offline Translation

Single sentence with placeholder protection, glossary, and timing stats:
```bash
./build/bergamot-native/breezly_bergamot_cli \
    --manifest=models/manifest.ini \
    --from=en --to=pl \
    --placeholders \
    --glossary="Mana=Mana" \
    --glossary="HP=PŻ" \
    --stats \
    --text="Player {hero} drank a Mana potion and restored 50 HP!"
```

Reverse direction (`pl -> en`) in streaming mode:
```bash
./build/bergamot-native/breezly_bergamot_cli \
    --manifest=models/manifest.ini \
    --from=pl --to=en \
    --stream --stats \
    --text="Witaj świecie! To jest test lokalnego tłumaczenia offline."
```

Interactive mode (reads lines from `stdin`):
```bash
./build/bergamot-native/breezly_bergamot_cli --manifest=models/manifest.ini --from=en --to=pl
```

## 5. Architecture & Lifecycle Guarantees

- **Isolated native dependency:** When `BREEZLY_BERGAMOT_SDK_DIR` is unset (default),
  `Breezly::Bergamot` links no external libraries and `is_native_bergamot_available()` returns
  `false`.
- **Safe model-load error handling:** `NativeBergamotRuntime` enables Marian's
  `setThrowExceptionOnAbort(true)` via `std::call_once` so corrupt weights or vocabularies
  detected during model loading map to `TranslationErrorCode::model_load_failed` instead of
  calling `std::abort()`.
- **Clean unloading:** Each loaded `IBergamotModelSession` owns both its Marian `TranslationModel`
  and `AsyncService` worker pool. Releasing the last `ModelLease` joins worker threads before
  releasing weights and workspace buffers — compatible with external memory managers.
- **Safe cancellation & bounded in-flight work:** `std::stop_token` cancellation during translation
  exits immediately while keeping callback state alive via `std::shared_ptr`, and an internal
  `InFlightLimiter` bounds concurrent `AsyncService` tasks to `cpu_threads` so repeated cancelled
  requests cannot queue unbounded background work.
- **External YAML config opt-in:** Manifest entries declaring `config = ...` are rejected by
  default because Marian parses external YAML directly (bypassing `ModelManifest` path containment
  and overriding `BergamotRuntimeConfig`). Set `BergamotRuntimeConfig::allow_external_config_file =
  true` only for trusted manifests.

## 6. Third-Party Licenses & Distribution Notice

The Breezly repository does not bundle Bergamot sources or model weights. However, any application
or binary **distributed** with the native Bergamot backend and/or Mozilla models must comply with
their respective licenses and include third-party notices:

| Component | Typical License | Notes |
| :--- | :--- | :--- |
| `browsermt/bergamot-translator` | **MPL-2.0** | File-level weak copyleft; unmodified use in commercial/closed-source apps is permitted with notice + source link/availability of modified MPL files |
| Mozilla Firefox Translations models | **MPL-2.0** | Include license notice alongside distributed model files |
| `marian-dev`, `intgemm`, `ssplit-cpp`, `yaml-cpp`, `spdlog` | **MIT** | Permissive; retain copyright/license notice |
| `sentencepiece`, `ruy` | **Apache-2.0** | Permissive; retain license + NOTICE where applicable |
| `PCRE2`, `OpenBLAS` | **BSD-3-Clause** | Permissive; retain copyright/license notice |
