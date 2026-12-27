#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>

#include "breezly/engines/bergamot/bergamot_config_builder.hpp"
#include "breezly/engines/bergamot/bergamot_runtime.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif

#if __has_include("common/logging.h")
#include "common/logging.h"
#endif
#include "translator/parser.h"
#include "translator/response.h"
#include "translator/response_options.h"
#include "translator/service.h"
#include "translator/translation_model.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace breezly::engines {
namespace {

// By default Marian's ABORT() macro calls std::abort(), which would terminate the host process on
// corrupted model weights or vocabulary files. Enable exception-on-abort once before any Marian
// worker thread starts so errors convert cleanly into Breezly TranslationError results.
void ensure_marian_throws_on_abort() {
    static std::once_flag flag;
    std::call_once(flag, [] {
        using namespace marian;
        setThrowExceptionOnAbort(true);
    });
}

// Bounds the number of concurrently queued/executing AsyncService requests (including orphaned
// requests whose caller exited early via std::stop_token, since Bergamot SDK has no native
// per-request cancellation API).
struct InFlightLimiter {
    std::mutex mutex;
    std::condition_variable_any cv;
    std::size_t in_flight = 0;
    std::size_t max_in_flight = 1;

    explicit InFlightLimiter(std::size_t limit) noexcept
        : max_in_flight(std::max<std::size_t>(1, limit)) {}

    [[nodiscard]] bool acquire(std::stop_token stop) {
        std::unique_lock lock(mutex);
        if (!cv.wait(lock, stop, [&] { return in_flight < max_in_flight; }) ||
            stop.stop_requested()) {
            return false;
        }
        ++in_flight;
        return true;
    }

    void release() noexcept {
        {
            std::lock_guard lock(mutex);
            if (in_flight > 0) {
                --in_flight;
            }
        }
        cv.notify_all();
    }
};

struct InFlightSlot {
    std::shared_ptr<InFlightLimiter> limiter;
    std::atomic<bool> released{false};

    explicit InFlightSlot(std::shared_ptr<InFlightLimiter> lim) noexcept
        : limiter(std::move(lim)) {}

    void release_once() noexcept {
        if (!released.exchange(true, std::memory_order_acq_rel) && limiter) {
            limiter->release();
        }
    }

    ~InFlightSlot() {
        release_once();
    }
};

class NativeBergamotSession final : public IBergamotModelSession {
   public:
    NativeBergamotSession(std::string engine_id, BergamotRuntimeConfig runtime_config,
                          std::shared_ptr<marian::bergamot::TranslationModel> model,
                          std::unique_ptr<marian::bergamot::AsyncService> service)
        : engine_id_(std::move(engine_id)),
          runtime_config_(std::move(runtime_config)),
          limiter_(std::make_shared<InFlightLimiter>(runtime_config_.cpu_threads)),
          model_(std::move(model)),
          service_(std::move(service)) {}

    // Member destruction order destroys `service_` first (joining all worker threads and running
    // any in-flight callbacks) before releasing `model_` and `limiter_`.
    ~NativeBergamotSession() override = default;

    Result<std::string> translate(const LanguagePair&, std::string_view text,
                                  std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                    engine_id_};
        }
        if (text.empty()) {
            return std::string{};
        }

        if (!limiter_->acquire(stop)) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                    engine_id_};
        }

        // Heap-allocated shared state guarantees that if the caller exits early due to
        // std::stop_token cancellation, the worker thread callback never touches freed memory.
        struct PendingTranslation {
            std::mutex mutex;
            std::condition_variable_any cv;
            bool done = false;
            std::string translated_text;
            std::string error_message;
        };

        std::shared_ptr<InFlightSlot> slot;
        std::shared_ptr<PendingTranslation> pending;
        try {
            slot = std::make_shared<InFlightSlot>(limiter_);
            pending = std::make_shared<PendingTranslation>();
        } catch (const std::bad_alloc&) {
            if (!slot) {
                limiter_->release();
            }
            return TranslationError{TranslationErrorCode::insufficient_memory,
                                    "Bergamot translation allocation failed", engine_id_};
        }

        marian::bergamot::ResponseOptions response_options{};
        response_options.HTML = runtime_config_.html_mode;

        try {
            // Move `slot` into the callback so it remains pinned until Bergamot completes even if
            // the caller cancels early, and releases automatically if `translate()` throws.
            service_->translate(
                model_, std::string(text),
                [pending, slot = std::move(slot)](marian::bergamot::Response&& response) {
                    std::string out;
                    std::string err;
                    try {
                        out = std::move(response.target.text);
                    } catch (const std::exception& e) {
                        err = e.what();
                    } catch (...) {
                        err = "Unknown exception while reading Bergamot response";
                    }
                    {
                        std::lock_guard lock(pending->mutex);
                        pending->translated_text = std::move(out);
                        pending->error_message = std::move(err);
                        pending->done = true;
                    }
                    pending->cv.notify_all();
                    slot->release_once();
                },
                response_options);
        } catch (const std::bad_alloc&) {
            return TranslationError{TranslationErrorCode::insufficient_memory,
                                    "Bergamot translation allocation failed", engine_id_};
        } catch (const std::exception& e) {
            return TranslationError{TranslationErrorCode::translation_failed,
                                    std::string("Bergamot translate failed: ") + e.what(),
                                    engine_id_};
        } catch (...) {
            return TranslationError{TranslationErrorCode::translation_failed,
                                    "Unknown exception submitting Bergamot translation request",
                                    engine_id_};
        }

        std::unique_lock lock(pending->mutex);
        if (!pending->cv.wait(lock, stop, [&] { return pending->done; }) || stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                    engine_id_};
        }
        if (!pending->error_message.empty()) {
            return TranslationError{TranslationErrorCode::translation_failed,
                                    pending->error_message, engine_id_};
        }
        return std::move(pending->translated_text);
    }

   private:
    std::string engine_id_;
    BergamotRuntimeConfig runtime_config_;
    std::shared_ptr<InFlightLimiter> limiter_;
    // Declaration order is load-bearing: `service_` must be destroyed before `model_`.
    std::shared_ptr<marian::bergamot::TranslationModel> model_;
    std::unique_ptr<marian::bergamot::AsyncService> service_;
};

class NativeBergamotRuntime final : public IBergamotRuntime {
   public:
    bool is_available() const noexcept override {
        return true;
    }

    Result<std::unique_ptr<IBergamotModelSession>> load_session(
        const ModelPackageEntry& package, const BergamotRuntimeConfig& runtime_config,
        std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                    package.engine_id};
        }

        ensure_marian_throws_on_abort();

        try {
            marian::bergamot::TranslationModel::Config options;
            if (package.artifacts.config_file && !package.artifacts.config_file->empty()) {
                if (!runtime_config.allow_external_config_file) {
                    return TranslationError{
                        TranslationErrorCode::invalid_argument,
                        "External Bergamot config file requires "
                        "BergamotRuntimeConfig::allow_external_config_file = true",
                        package.engine_id,
                    };
                }
                const auto u8_cfg = package.artifacts.config_file->generic_u8string();
                const std::string cfg_utf8(reinterpret_cast<const char*>(u8_cfg.data()),
                                           u8_cfg.size());
                options = marian::bergamot::parseOptionsFromFilePath(cfg_utf8);
            } else {
                auto yaml = build_bergamot_marian_yaml(package, runtime_config);
                if (!yaml) {
                    return std::move(yaml).error();
                }
                options = marian::bergamot::parseOptionsFromString(yaml.value());
            }

            if (stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                        package.engine_id};
            }

            auto model = std::make_shared<marian::bergamot::TranslationModel>(
                options, runtime_config.cpu_threads);

            if (stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                        package.engine_id};
            }

            marian::bergamot::AsyncService::Config service_config{};
            service_config.numWorkers = runtime_config.cpu_threads;
            // Breezly::Core owns translation caching; keep Bergamot's internal cache disabled.
            service_config.cacheSize = 0;

            auto service = std::make_unique<marian::bergamot::AsyncService>(service_config);

            return std::unique_ptr<IBergamotModelSession>(std::make_unique<NativeBergamotSession>(
                package.engine_id, runtime_config, std::move(model), std::move(service)));
        } catch (const std::bad_alloc&) {
            return TranslationError{TranslationErrorCode::insufficient_memory,
                                    "Out of memory while loading Bergamot model",
                                    package.engine_id};
        } catch (const std::exception& e) {
            return TranslationError{TranslationErrorCode::model_load_failed,
                                    std::string("Bergamot failed to load model: ") + e.what(),
                                    package.engine_id};
        } catch (...) {
            return TranslationError{TranslationErrorCode::model_load_failed,
                                    "Unknown exception while loading Bergamot model",
                                    package.engine_id};
        }
    }
};

}  // namespace

bool is_native_bergamot_available() noexcept {
    return true;
}

std::shared_ptr<IBergamotRuntime> make_native_bergamot_runtime() {
    ensure_marian_throws_on_abort();
    return std::make_shared<NativeBergamotRuntime>();
}

}  // namespace breezly::engines
