// Self-contained example demonstrating a custom multi-slot, byte-budgeted LRU IModelProvider
// implemented purely in C++20 with zero external dependencies.
//
// Highlights:
// - Keeps multiple models resident concurrently within a fixed byte budget.
// - Respects ModelDescriptor::resident_memory_bytes, loading_peak_bytes, workspace_memory_bytes,
//   and max_concurrency per model slot.
// - Evicts idle models in LRU order with model destruction running outside internal mutexes.
// - Supports parallel translations across different models and cooperative std::stop_token wait.
// - Uses an aliasing std::shared_ptr in ModelLease so leases safely outlive the provider.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "breezly/cache/translation_cache.hpp"
#include "breezly/resource/model_provider.hpp"
#include "breezly/translator.hpp"

using namespace breezly;

namespace {

constexpr std::size_t kMiB = 1024ULL * 1024ULL;

struct ProviderStats {
    std::size_t budget_bytes = 0;
    std::size_t reserved_bytes = 0;
    std::size_t resident_models = 0;
    std::uint64_t cache_hits = 0;
    std::uint64_t loads = 0;
    std::uint64_t lru_evictions = 0;
};

class BudgetedLruModelProvider final : public IModelProvider {
   public:
    explicit BudgetedLruModelProvider(std::size_t budget_bytes)
        : state_(std::make_shared<State>(budget_bytes)) {}

    Result<ModelLease> acquire(const std::shared_ptr<ITranslationEngine>& engine,
                               const ModelDescriptor& model, std::stop_token stop = {}) override {
        if (!engine || model.engine_id.empty() || model.model_id.empty() || model.version.empty() ||
            model.max_concurrency == 0) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Invalid engine or ModelDescriptor", model.engine_id};
        }
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Acquisition cancelled",
                                    model.engine_id};
        }

        const std::size_t resident = model.resident_memory_bytes.value_or(0);
        const std::size_t peak = std::max(resident, model.loading_peak_bytes.value_or(resident));
        const std::size_t workspace = model.workspace_memory_bytes.value_or(0);
        constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
        if (workspace > kMaxSize - resident) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "ModelDescriptor memory hints overflow size_t",
                                    model.engine_id};
        }
        const std::size_t active_footprint = resident + workspace;
        const std::size_t cold_reserve = std::max(peak, active_footprint);
        try {
            const std::string key = make_key(engine.get(), model);

            std::unique_lock lock(state_->mutex);
            while (true) {
                if (stop.stop_requested()) {
                    return TranslationError{TranslationErrorCode::cancelled,
                                            "Acquisition cancelled", model.engine_id};
                }

                auto it = state_->slots.find(key);
                if (it != state_->slots.end()) {
                    Slot& slot = it->second;
                    if (slot.loading || slot.active_leases >= slot.max_concurrency) {
                        state_->cv.wait(lock, stop, [&] {
                            const auto cur = state_->slots.find(key);
                            return cur == state_->slots.end() ||
                                   (!cur->second.loading &&
                                    cur->second.active_leases < cur->second.max_concurrency);
                        });
                        continue;
                    }
                    if (slot.model) {
                        // Warm hit: reserve only per-call workspace bytes.
                        if (slot.workspace_bytes > state_->budget_bytes - state_->reserved_bytes) {
                            std::vector<EvictedModel> victims;
                            if (evict_idle_for_locked(slot.workspace_bytes, key, victims)) {
                                lock.unlock();
                                victims.clear();
                                lock.lock();
                                continue;
                            }
                            if (has_in_flight_or_leased_locked()) {
                                const std::uint64_t obs_epoch = state_->release_epoch;
                                state_->cv.wait(lock, stop,
                                                [&] { return state_->release_epoch != obs_epoch; });
                                continue;
                            }
                            return TranslationError{
                                TranslationErrorCode::insufficient_memory,
                                "Model workspace exceeds available memory budget",
                                model.engine_id,
                            };
                        }

                        state_->reserved_bytes += slot.workspace_bytes;
                        ++slot.active_leases;
                        slot.last_used = ++state_->lru_clock;
                        ++state_->cache_hits;
                        return make_lease_locked(key, slot.model.get(), slot.workspace_bytes,
                                                 model.engine_id);
                    }
                }

                // Cold load path.
                if (cold_reserve > state_->budget_bytes) {
                    return TranslationError{
                        TranslationErrorCode::insufficient_memory,
                        "Model memory requirement exceeds total provider budget",
                        model.engine_id,
                    };
                }
                if (cold_reserve > state_->budget_bytes - state_->reserved_bytes) {
                    std::vector<EvictedModel> victims;
                    if (evict_idle_for_locked(cold_reserve, key, victims)) {
                        lock.unlock();
                        victims.clear();
                        lock.lock();
                        continue;
                    }
                    if (has_in_flight_or_leased_locked()) {
                        const std::uint64_t obs_epoch = state_->release_epoch;
                        state_->cv.wait(lock, stop,
                                        [&] { return state_->release_epoch != obs_epoch; });
                        continue;
                    }
                    return TranslationError{
                        TranslationErrorCode::insufficient_memory,
                        "Insufficient memory budget to load model",
                        model.engine_id,
                    };
                }

                // Insert slot BEFORE adjusting reserved_bytes so std::bad_alloc never leaks budget.
                auto [slot_it, inserted] = state_->slots.try_emplace(key);
                (void)inserted;
                Slot& slot = slot_it->second;
                state_->reserved_bytes += cold_reserve;
                slot.engine = engine;
                slot.resident_bytes = resident;
                slot.workspace_bytes = workspace;
                slot.max_concurrency = model.max_concurrency;
                slot.loading = true;
                lock.unlock();

                Result<std::unique_ptr<ITranslationModel>> loaded = TranslationError{
                    TranslationErrorCode::model_load_failed, "Load aborted", model.engine_id};
                try {
                    loaded = engine->load_model(model, stop);
                } catch (const std::bad_alloc&) {
                    loaded = TranslationError{TranslationErrorCode::insufficient_memory,
                                              "Out of memory while loading model", model.engine_id};
                } catch (const std::exception& e) {
                    loaded = TranslationError{TranslationErrorCode::model_load_failed, e.what(),
                                              model.engine_id};
                } catch (...) {
                    loaded =
                        TranslationError{TranslationErrorCode::model_load_failed,
                                         "Unknown exception while loading model", model.engine_id};
                }

                lock.lock();
                if (!loaded || !loaded.value() || stop.stop_requested()) {
                    EvictedModel discard;
                    if (auto erase_it = state_->slots.find(key); erase_it != state_->slots.end()) {
                        discard.engine = std::move(erase_it->second.engine);
                        state_->slots.erase(erase_it);
                    }
                    if (loaded) {
                        discard.model = std::move(loaded).value();
                    }
                    state_->reserved_bytes -= cold_reserve;
                    ++state_->release_epoch;
                    state_->cv.notify_all();
                    lock.unlock();
                    discard.model.reset();
                    discard.engine.reset();

                    if (stop.stop_requested()) {
                        return TranslationError{TranslationErrorCode::cancelled,
                                                "Model load cancelled", model.engine_id};
                    }
                    if (!loaded) {
                        return std::move(loaded).error();
                    }
                    return TranslationError{TranslationErrorCode::model_load_failed,
                                            "Engine returned a null model instance",
                                            model.engine_id};
                }

                // Shrink peak load reservation down to (resident + workspace) for the first lease.
                state_->reserved_bytes -= (cold_reserve - active_footprint);
                Slot& ready = state_->slots.at(key);
                ready.model = std::move(loaded).value();
                ready.loading = false;
                ready.active_leases = 1;
                ready.last_used = ++state_->lru_clock;
                ++state_->loads;
                ++state_->release_epoch;
                state_->cv.notify_all();
                return make_lease_locked(key, ready.model.get(), workspace, model.engine_id);
            }
        } catch (const std::bad_alloc&) {
            return TranslationError{TranslationErrorCode::insufficient_memory,
                                    "Provider allocation failed", model.engine_id};
        } catch (...) {
            return TranslationError{TranslationErrorCode::internal_error,
                                    "Unexpected exception in model provider", model.engine_id};
        }
    }

    std::size_t trim_idle() {
        std::vector<EvictedModel> victims;
        {
            std::lock_guard lock(state_->mutex);
            for (auto it = state_->slots.begin(); it != state_->slots.end();) {
                Slot& slot = it->second;
                if (!slot.loading && slot.active_leases == 0 && slot.model) {
                    state_->reserved_bytes -= slot.resident_bytes;
                    victims.push_back(EvictedModel{std::move(slot.engine), std::move(slot.model)});
                    it = state_->slots.erase(it);
                } else {
                    ++it;
                }
            }
            if (!victims.empty()) {
                ++state_->release_epoch;
                state_->cv.notify_all();
            }
        }
        // Destroy evicted models outside the mutex.
        return victims.size();
    }

    [[nodiscard]] ProviderStats stats() const {
        std::lock_guard lock(state_->mutex);
        std::size_t resident_count = 0;
        for (const auto& [_, slot] : state_->slots) {
            if (slot.model) {
                ++resident_count;
            }
        }
        return ProviderStats{state_->budget_bytes, state_->reserved_bytes, resident_count,
                             state_->cache_hits,   state_->loads,          state_->lru_evictions};
    }

   private:
    // Engine is declared BEFORE model so C++ destroys model before releasing the engine.
    struct EvictedModel {
        std::shared_ptr<ITranslationEngine> engine;
        std::unique_ptr<ITranslationModel> model;
    };

    struct Slot {
        std::shared_ptr<ITranslationEngine> engine;
        std::unique_ptr<ITranslationModel> model;
        std::size_t resident_bytes = 0;
        std::size_t workspace_bytes = 0;
        std::size_t max_concurrency = 1;
        std::size_t active_leases = 0;
        bool loading = false;
        std::uint64_t last_used = 0;
    };

    struct State {
        explicit State(std::size_t budget) : budget_bytes(budget) {}

        std::mutex mutex;
        std::condition_variable_any cv;
        std::size_t budget_bytes = 0;
        std::size_t reserved_bytes = 0;
        std::uint64_t lru_clock = 0;
        std::uint64_t release_epoch = 0;
        std::uint64_t cache_hits = 0;
        std::uint64_t loads = 0;
        std::uint64_t lru_evictions = 0;
        std::unordered_map<std::string, Slot> slots;
    };

    struct LeaseControl {
        std::shared_ptr<State> state;
        std::string key;
        std::size_t workspace_bytes = 0;

        LeaseControl(std::shared_ptr<State> s, std::string k, std::size_t ws) noexcept
            : state(std::move(s)), key(std::move(k)), workspace_bytes(ws) {}
        LeaseControl(const LeaseControl&) = delete;
        LeaseControl& operator=(const LeaseControl&) = delete;

        ~LeaseControl() {
            if (!state) {
                return;
            }
            {
                std::lock_guard lock(state->mutex);
                auto it = state->slots.find(key);
                if (it != state->slots.end() && it->second.active_leases > 0) {
                    --it->second.active_leases;
                    it->second.last_used = ++state->lru_clock;
                }
                state->reserved_bytes -= workspace_bytes;
                ++state->release_epoch;
            }
            state->cv.notify_all();
        }
    };

    static std::string make_key(const ITranslationEngine* engine, const ModelDescriptor& model) {
        const std::string ptr_id = std::to_string(reinterpret_cast<std::uintptr_t>(engine));
        std::string key;
        key.reserve(ptr_id.size() + model.engine_id.size() + model.model_id.size() +
                    model.version.size() + 3);
        key.append(ptr_id);
        key.push_back('\0');
        key.append(model.engine_id);
        key.push_back('\0');
        key.append(model.model_id);
        key.push_back('\0');
        key.append(model.version);
        return key;
    }

    Result<ModelLease> make_lease_locked(const std::string& key, ITranslationModel* raw_model,
                                         std::size_t workspace_bytes,
                                         const std::string& engine_id) {
        try {
            auto control = std::make_shared<LeaseControl>(state_, key, workspace_bytes);
            std::shared_ptr<ITranslationModel> aliased(std::move(control), raw_model);
            return ModelLease(std::move(aliased));
        } catch (const std::bad_alloc&) {
            auto it = state_->slots.find(key);
            if (it != state_->slots.end() && it->second.active_leases > 0) {
                --it->second.active_leases;
            }
            state_->reserved_bytes -= workspace_bytes;
            ++state_->release_epoch;
            state_->cv.notify_all();
            return TranslationError{TranslationErrorCode::insufficient_memory,
                                    "Failed to allocate ModelLease control block", engine_id};
        }
    }

    bool has_in_flight_or_leased_locked() const {
        for (const auto& [_, slot] : state_->slots) {
            if (slot.loading || slot.active_leases > 0) {
                return true;
            }
        }
        return false;
    }

    bool evict_idle_for_locked(std::size_t required_bytes, const std::string& skip_key,
                               std::vector<EvictedModel>& victims) {
        struct Candidate {
            std::string key;
            std::uint64_t last_used;
            std::size_t resident_bytes;
        };
        std::vector<Candidate> idle;
        std::size_t reclaimable = 0;
        for (const auto& [k, slot] : state_->slots) {
            if (k == skip_key || slot.loading || slot.active_leases > 0 || !slot.model) {
                continue;
            }
            idle.push_back({k, slot.last_used, slot.resident_bytes});
            reclaimable += slot.resident_bytes;
        }
        const std::size_t available = state_->budget_bytes - state_->reserved_bytes;
        if (available + reclaimable < required_bytes) {
            return false;
        }

        std::sort(idle.begin(), idle.end(),
                  [](const Candidate& a, const Candidate& b) { return a.last_used < b.last_used; });

        std::size_t freed = 0;
        for (const auto& cand : idle) {
            if (available + freed >= required_bytes) {
                break;
            }
            auto it = state_->slots.find(cand.key);
            if (it != state_->slots.end() && it->second.model) {
                state_->reserved_bytes -= it->second.resident_bytes;
                freed += it->second.resident_bytes;
                victims.push_back(
                    EvictedModel{std::move(it->second.engine), std::move(it->second.model)});
                state_->slots.erase(it);
                ++state_->lru_evictions;
            }
        }
        if (!victims.empty()) {
            ++state_->release_epoch;
            state_->cv.notify_all();
        }
        return !victims.empty();
    }

    std::shared_ptr<State> state_;
};

// Lightweight mock engine demonstrating memory hints and lifecycle events.
std::mutex& log_mutex() {
    static std::mutex m;
    return m;
}

class DemoModel final : public ITranslationModel {
   public:
    explicit DemoModel(std::string id) : id_(std::move(id)) {
        std::lock_guard lk(log_mutex());
        std::cout << "  [+] Loaded model: " << id_ << '\n';
    }
    ~DemoModel() override {
        std::lock_guard lk(log_mutex());
        std::cout << "  [-] Unloaded model: " << id_ << '\n';
    }

    Result<EngineTranslationResult> translate(const EngineTranslationRequest& req,
                                              std::stop_token) override {
        std::string out;
        out.reserve(id_.size() + 3 + req.text.size());
        out.push_back('[');
        out.append(id_);
        out.append("] ");
        out.append(req.text);
        return EngineTranslationResult{std::move(out)};
    }

   private:
    std::string id_;
};

class DemoEngine final : public ITranslationEngine {
   public:
    EngineDescriptor descriptor() const override {
        return EngineDescriptor{"demo-nmt"};
    }
    bool supports(const LanguagePair& pair) const override {
        return pair.source != pair.target;
    }

    Result<ModelDescriptor> resolve_model(const LanguagePair& pair) const override {
        ModelDescriptor d;
        d.model_id = pair.source + "-" + pair.target;
        d.engine_id = "demo-nmt";
        d.version = "1.0";
        d.supported_pairs = {pair};
        d.resident_memory_bytes = 64 * kMiB;
        d.loading_peak_bytes = 96 * kMiB;
        d.workspace_memory_bytes = 16 * kMiB;
        d.max_concurrency = 1;
        return d;
    }

    Result<std::unique_ptr<ITranslationModel>> load_model(const ModelDescriptor& model,
                                                          std::stop_token) override {
        return std::unique_ptr<ITranslationModel>(std::make_unique<DemoModel>(model.model_id));
    }
};

}  // namespace

int main() {
    // 180 MiB budget fits two 64 MiB resident models simultaneously (64 + 96 peak = 160 MiB)
    // and automatically evicts the least-recently-used idle model when a 3rd pair is loaded.
    auto provider = std::make_shared<BudgetedLruModelProvider>(180 * kMiB);
    auto engine = std::make_shared<DemoEngine>();
    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine, TranslatorConfig{}, provider, cache);

    // 1. Run two different language pairs concurrently across threads (both stay resident).
    auto f1 = std::async(std::launch::async, [&] {
        return translator.translate({"Player {hero} restored 50 HP!", {"en", "pl"}});
    });
    auto f2 = std::async(std::launch::async, [&] {
        return translator.translate({"Smok spi w ciemnej jaskini.", {"pl", "en"}});
    });
    const auto r1 = f1.get();
    const auto r2 = f2.get();
    if (!r1 || !r2) {
        std::cerr << "Parallel translation failed\n";
        return 1;
    }
    std::cout << "=> " << r1.value().text << '\n';
    std::cout << "=> " << r2.value().text << '\n';

    // 2. Refresh en->pl recency (model cache hit, no reload).
    const auto r3 = translator.translate({"Another warm line.", {"en", "pl"}});
    if (!r3) {
        std::cerr << "Warm translation failed: " << r3.error().message << '\n';
        return 1;
    }
    std::cout << "=> " << r3.value().text << '\n';

    // 3. Requesting a 3rd pair exceeds 180 MiB -> LRU evicts pl->en, keeps en->pl resident.
    const auto r4 = translator.translate({"Der Drache erwacht!", {"de", "en"}});
    if (!r4) {
        std::cerr << "Third pair failed: " << r4.error().message << '\n';
        return 1;
    }
    std::cout << "=> " << r4.value().text << '\n';

    const ProviderStats st = provider->stats();
    std::cout << "Provider stats: resident_models=" << st.resident_models << " loads=" << st.loads
              << " hits=" << st.cache_hits << " lru_evictions=" << st.lru_evictions
              << " reserved_mib=" << (st.reserved_bytes / kMiB) << '\n';

    // 4. Explicitly trim all idle models (e.g. when the app enters background).
    const std::size_t trimmed = provider->trim_idle();
    std::cout << "Trimmed idle models: " << trimmed << '\n';
    return (st.resident_models == 2 && st.loads == 3 && st.lru_evictions == 1 && trimmed == 2) ? 0
                                                                                               : 1;
}
