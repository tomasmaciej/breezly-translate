# Google ML Kit Mobile Bridges (Android & iOS)

Google ML Kit On-Device Translation is a mobile-only SDK (Android and iOS). `Breezly::MlKit`
provides the platform-independent `IMlKitPlatformBridge` / `MlKitCBridgeVtable` adapter and ships
reference native bridges for both mobile platforms under `engines/mlkit/platforms/`:

- **Android (Kotlin + JNI):** `engines/mlkit/platforms/android/BreezlyMlKitBridge.kt` and
  `engines/mlkit/platforms/android/mlkit_android_jni_bridge.cpp`
- **iOS (Objective-C++ ARC + Swift helper):** `engines/mlkit/platforms/ios/mlkit_ios_bridge.mm`
  and `engines/mlkit/platforms/ios/BreezlyMlKitBridge.swift`

Desktop builds (Linux, macOS, Windows) do not compile either bridge unless explicitly enabled, so
`Breezly::Core` and `Breezly::MlKit` remain free of mobile SDK dependencies on desktop.

---

## 1. Android Integration (JNI + Kotlin)

### 1.1 Gradle dependency

Add Google ML Kit Translate to your app/library module `build.gradle.kts`:

```kotlin
dependencies {
    implementation("com.google.mlkit:translate:17.0.3")
}
```

Include `engines/mlkit/platforms/android/BreezlyMlKitBridge.kt` in your Kotlin source set.

### 1.2 CMake / Android NDK configuration

When cross-compiling with the Android NDK toolchain (`ANDROID` is automatically defined by NDK
CMake), `BREEZLY_MLKIT_ANDROID_JNI` defaults to `ON` and compiles `mlkit_android_jni_bridge.cpp`
into `Breezly::MlKit`:

```cmake
add_subdirectory(external/breezly-translate)
target_link_libraries(my_game_native PRIVATE Breezly::MlKit)
```

### 1.3 Wiring Kotlin to C++

```cpp
#include "breezly/engines/mlkit/mlkit_android_jni_bridge.hpp"
#include "breezly/engines/mlkit/mlkit_engine.hpp"
#include "breezly/translator.hpp"

extern "C" JNIEXPORT jlong JNICALL
Java_com_example_game_TranslatorBridge_nativeCreate(JNIEnv* env, jobject, jobject kt_bridge) {
    JavaVM* jvm = nullptr;
    if (env->GetJavaVM(&jvm) != JNI_OK || !jvm) {
        return 0;
    }
    auto bridge_res = breezly::engines::make_android_mlkit_bridge(jvm, kt_bridge);
    if (!bridge_res) {
        return 0;
    }
    breezly::engines::MlKitEngineConfig cfg;
    cfg.download_policy = breezly::engines::MlKitDownloadPolicy::download_on_demand_wifi_only;
    auto engine_res = breezly::engines::MlKitEngine::create(std::move(bridge_res).value(), cfg);
    if (!engine_res) {
        return 0;
    }
    return reinterpret_cast<jlong>(new breezly::Translator(std::move(engine_res).value()));
}
```

### 1.4 ProGuard / R8 keep rules

Because `mlkit_android_jni_bridge.cpp` resolves Kotlin methods via `GetMethodID`, add these rules
to `proguard-rules.pro`:

```proguard
-keep class com.breezly.translate.mlkit.BreezlyMlKitBridge {
    public boolean supportsLanguage(java.lang.String);
    public int modelStatus(java.lang.String, java.lang.String);
    public int ensureDownloaded(java.lang.String, java.lang.String, boolean);
    public int ensureDownloadedCancellable(long, java.lang.String, java.lang.String, boolean);
    public byte[] translateUtf8(java.lang.String, java.lang.String, byte[]);
    public byte[] translateUtf8Cancellable(long, java.lang.String, java.lang.String, byte[]);
    public void cancelOperation(long);
    public void close();
}
```

### 1.5 Android design guarantees

- **Single-pass lossless UTF-8 (`byte[]`):** Input and output text cross JNI as raw UTF-8 `byte[]`
  instead of `NewStringUTF` / `GetStringUTFChars` (which use Modified UTF-8 and corrupt 4-byte
  emoji/CJK), delivered directly via `MlKitOutputSink` (`translate_to_sink`) in a single inference
  pass without retrying on large output expansions.
- **Low-overhead thread attach/detach:** Native C++ worker threads attach once via a `thread_local`
  guard and detach automatically when the thread exits, avoiding per-call ART attach/detach overhead.
- **Cooperative `std::stop_token` cancellation:** `ensureDownloadedCancellable` and
  `translateUtf8Cancellable` register a per-operation latch unblocked immediately by
  `cancelOperation(opId)` when C++ requests cancellation, while keeping `Translator` references and
  download counters pinned until the underlying ML Kit `Task` completes. Note that Google Play
  Services ML Kit does not expose a native cancellation API for queued model downloads (e.g.
  `requireWifi = true` while offline), so `deleteDownloadedLanguage()` for that language remains
  blocked until the underlying SDK `Task` settles.
- **Deletion vs. in-flight safety:** `deleteDownloadedLanguage()` refuses to delete a language
  model while any download or translation using that language is in flight.
- **Strict script handling:** Both mobile bridges map `zh-Hans` to ML Kit's Simplified Chinese
  (`zh`) and refuse to silently downgrade `zh-Hant` to Simplified Chinese.
- **No JNI local-ref leaks or pending exceptions:** Every local reference is managed via RAII and
  every JNI call checks and clears pending Java exceptions cleanly.
- **Safe LRU eviction under concurrency:** Cached ML Kit `Translator` clients are reference-counted
  while in flight, so LRU eviction or `close()` never terminates an active translation call.
- **Main-thread ANR guard:** Blocking `Tasks.await()` / latch waits refuse to run on the Android
  main looper and return an error instead of deadlocking the UI.

---

## 2. iOS Integration (Objective-C++ ARC + Swift)

### 2.1 Podfile dependency

Add Google ML Kit Translate to your iOS `Podfile`:

```ruby
platform :ios, '15.5'

target 'MyGame' do
  pod 'GoogleMLKit/Translate', '8.0.0'
end
```

### 2.2 CMake / Xcode setup

Either add `engines/mlkit/platforms/ios/mlkit_ios_bridge.mm` directly to your Xcode target (with
ARC enabled, the Xcode default) or enable it in an iOS CMake build:

```bash
cmake -B build-ios -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DBREEZLY_MLKIT_IOS_OBJCXX=ON
```

*(Optionally include `engines/mlkit/platforms/ios/BreezlyMlKitBridge.swift` in your Swift target
for async/await model pre-downloading and storage cleanup in app settings.)*

### 2.3 Wiring in C++ / Objective-C++

```cpp
#include "breezly/engines/mlkit/mlkit_ios_bridge.hpp"
#include "breezly/engines/mlkit/mlkit_engine.hpp"
#include "breezly/translator.hpp"

auto bridge_res = breezly::engines::make_ios_mlkit_bridge();
if (bridge_res) {
    breezly::engines::MlKitEngineConfig cfg;
    cfg.download_policy = breezly::engines::MlKitDownloadPolicy::download_on_demand_wifi_only;
    auto engine = breezly::engines::MlKitEngine::create(std::move(bridge_res).value(), cfg).value();
    breezly::Translator translator(std::move(engine));
    // Invoke translator.translate(...) from a background queue / C++ worker thread.
}
```

### 2.4 iOS design guarantees

- **Main-thread deadlock guard:** ML Kit iOS executes completion blocks on the main queue. Calling
  blocking `translate` or `ensure_downloaded` on `[NSThread isMainThread]` fails fast with an error
  instead of deadlocking the semaphore wait.
- **Single-pass UTF-8 output & cooperative cancellation:** `translate_to_sink`
  (`MlKitOutputSink`) delivers UTF-8 output in a single inference pass without retrying on large
  expansions, and `ensure_downloaded_cancellable` / `translate_cancellable` / `translate_to_sink`
  wake `dispatch_semaphore_wait` immediately when `std::stop_token` fires,
  returning `cancelled` without racing against in-flight completion state while the GCD completion
  block safely releases `DownloadTracker` in the background.
- **Timeout, ARC & exception safety:** Completion blocks strongly retain `MLKTranslator`, wrap
  Objective-C/C++ work in `try/catch` + `@try/@catch` before signaling the semaphore, decrement
  `active_downloads` only when the callback completes, and release evicted LRU translators outside
  the mutex.
- **Built-in English handling:** Per Google's iOS ML Kit contract, `MLKTranslateRemoteModel` is
  never instantiated for `MLKTranslateLanguageEnglish` (treated as always downloaded).
- **Worker-thread `@autoreleasepool`:** Every bridge callback runs inside `@autoreleasepool` to
  prevent Foundation object buildup on long-lived C++ worker threads.

---

## 3. Language Tag Notes & Licensing

- **Script subtags & legacy codes:** Breezly's `to_mlkit_language_code()` normalizes Simplified
  Chinese (`zh-Hans`, `zh-Hans-CN`) to ML Kit's `zh`, canonicalizes legacy ISO 639-1 aliases
  (`iw` → `he`, `in` → `id`, `ji` → `yi`), and preserves other 4-letter ISO 15924 script subtags
  in Title-Case (such as `zh-Hant`). Both reference mobile bridges refuse to silently downgrade
  `zh-Hant` to Simplified Chinese (`zh`).
- **Per-model load locking:** `MlKitEngine::load_model()` synchronizes downloads per model ID so
  unrelated language pairs can download/load concurrently without blocking each other.
- **Storage footprint:** Each downloaded ML Kit language model takes roughly 30 MB on disk. Use
  `deleteDownloadedLanguage()` (Kotlin/Swift helpers) to prune unused languages.
- **Terms & notices:** The Breezly repository does not bundle Google ML Kit binaries. Applications
  linking Google ML Kit must comply with the Google ML Kit Terms of Service and include Google's
  standard open-source attribution notices.
