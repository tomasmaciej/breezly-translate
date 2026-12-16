#pragma once

#include <jni.h>

#include <memory>

#include "breezly/engines/mlkit/mlkit_bridge.hpp"
#include "breezly/result.hpp"

namespace breezly::engines {

// Creates an MlKitCBridgeVtable backed by an Android Kotlin/Java `BreezlyMlKitBridge` instance.
// Acquires a JNI global reference to `kotlin_bridge`, resolves method IDs up front, and releases
// the global reference (after calling `close()`) when `vtable.destroy_user_data` runs.
//
// Thread safety: all vtable callbacks attach/detach native worker threads automatically via
// `JavaVM`. Do NOT invoke blocking translation or download calls from the Android main/UI thread.
[[nodiscard]] Result<MlKitCBridgeVtable> make_android_mlkit_c_bridge_vtable(JavaVM* jvm,
                                                                            jobject kotlin_bridge);

// Convenience factory wrapping `make_android_mlkit_c_bridge_vtable()` into an IMlKitPlatformBridge.
[[nodiscard]] Result<std::shared_ptr<IMlKitPlatformBridge>> make_android_mlkit_bridge(
    JavaVM* jvm, jobject kotlin_bridge);

}  // namespace breezly::engines
