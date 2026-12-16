#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "breezly/engines/mlkit/mlkit_bridge.hpp"
#include "breezly/result.hpp"

namespace breezly::engines {

struct IosMlKitBridgeConfig {
    // Maximum number of MLKTranslator instances kept cached in memory simultaneously.
    std::size_t max_cached_translators = 4;
    // Maximum time to wait for on-demand model download before failing with an error.
    std::uint32_t download_timeout_seconds = 180;
    // Maximum time to wait for a single MLKTranslator inference call before failing.
    std::uint32_t translate_timeout_seconds = 30;
    // Maps to MLKModelDownloadConditions.allowsBackgroundDownloading.
    bool allow_background_downloading = true;
};

// Creates an MlKitCBridgeVtable backed directly by Google ML Kit Translate for iOS
// (GoogleMLKit/Translate) via Objective-C++.
//
// Thread safety: ML Kit iOS invokes completion handlers on the main queue. Never invoke
// blocking download or translate calls from the iOS main thread (they will fail fast instead
// of deadlocking).
[[nodiscard]] Result<MlKitCBridgeVtable> make_ios_mlkit_c_bridge_vtable(
    IosMlKitBridgeConfig config = {});

// Convenience factory wrapping `make_ios_mlkit_c_bridge_vtable()` into an IMlKitPlatformBridge.
[[nodiscard]] Result<std::shared_ptr<IMlKitPlatformBridge>> make_ios_mlkit_bridge(
    IosMlKitBridgeConfig config = {});

}  // namespace breezly::engines
