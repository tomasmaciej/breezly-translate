#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "breezly/engines/bergamot/bergamot_config_builder.hpp"
#include "breezly/engines/bergamot/bergamot_engine.hpp"
#include "breezly/engines/common/model_manifest.hpp"
#include "breezly/engines/mlkit/mlkit_engine.hpp"
#include "breezly/translator.hpp"

using namespace breezly;
using namespace breezly::engines;

#define CHECK(expr)                          \
    do {                                     \
        if (!(expr)) {                       \
            throw std::runtime_error(#expr); \
        }                                    \
    } while (false)

namespace {

template <typename T>
void expect_error(const Result<T>& result, TranslationErrorCode code) {
    CHECK(!result);
    CHECK(result.error().code == code);
}

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(std::string_view suffix) {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("breezly_engines_test_" + std::string(suffix) + "_" + std::to_string(stamp) + "_" +
                std::to_string(counter.fetch_add(1)));
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    std::filesystem::path write_file(const std::filesystem::path& rel, std::string_view content) {
        const auto full = path / rel;
        std::filesystem::create_directories(full.parent_path());
        std::ofstream out(full, std::ios::binary);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return full;
    }
};

class FakeBergamotSession final : public IBergamotModelSession {
   public:
    FakeBergamotSession(std::string model_id, std::atomic<int>& calls, bool throw_on_translate)
        : model_id_(std::move(model_id)), calls_(calls), throw_on_translate_(throw_on_translate) {}

    Result<std::string> translate(const LanguagePair& pair, std::string_view text,
                                  std::stop_token stop) override {
        ++calls_;
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Cancelled", "bergamot"};
        }
        if (throw_on_translate_) {
            throw std::runtime_error("marian internal error");
        }
        return "[bergamot:" + model_id_ + ":" + pair.source + "->" + pair.target + "] " +
               std::string(text);
    }

   private:
    std::string model_id_;
    std::atomic<int>& calls_;
    bool throw_on_translate_;
};

class FakeBergamotRuntime final : public IBergamotRuntime {
   public:
    std::atomic<int> loads{0};
    std::atomic<int> calls{0};
    bool throw_on_load = false;
    bool throw_on_translate = false;
    std::filesystem::path last_model_file;
    std::size_t last_workspace_mb = 0;

    bool is_available() const noexcept override {
        return true;
    }

    Result<std::unique_ptr<IBergamotModelSession>> load_session(
        const ModelPackageEntry& package, const BergamotRuntimeConfig& runtime_config,
        std::stop_token stop) override {
        ++loads;
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Cancelled", "bergamot"};
        }
        if (throw_on_load) {
            throw std::runtime_error("corrupted npz weights");
        }
        last_model_file = package.artifacts.model_file;
        last_workspace_mb = runtime_config.workspace_mb;
        return std::unique_ptr<IBergamotModelSession>(
            std::make_unique<FakeBergamotSession>(package.model_id, calls, throw_on_translate));
    }
};

class FakeMlKitBridge final : public IMlKitPlatformBridge {
   public:
    std::unordered_set<std::string> supported{"en", "pl", "de"};
    std::unordered_set<std::string> downloaded;
    std::atomic<int> download_calls{0};
    std::atomic<int> translate_calls{0};
    MlKitDownloadPolicy last_policy = MlKitDownloadPolicy::require_downloaded;
    bool fail_download = false;

    static std::string key(const LanguagePair& pair) {
        return pair.source + "->" + pair.target;
    }

    bool supports_language(std::string_view code) const override {
        return supported.contains(std::string(code));
    }

    Result<MlKitModelStatus> model_status(const LanguagePair& pair) const override {
        if (!supports_language(pair.source) || !supports_language(pair.target)) {
            return MlKitModelStatus::unavailable;
        }
        return downloaded.contains(key(pair)) ? MlKitModelStatus::downloaded
                                              : MlKitModelStatus::not_downloaded;
    }

    Result<std::monostate> ensure_model_downloaded(const LanguagePair& pair,
                                                   MlKitDownloadPolicy policy,
                                                   std::stop_token stop) override {
        ++download_calls;
        last_policy = policy;
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Download cancelled",
                                    "google_mlkit"};
        }
        if (fail_download) {
            return TranslationError{TranslationErrorCode::model_load_failed, "No network",
                                    "google_mlkit"};
        }
        downloaded.insert(key(pair));
        return std::monostate{};
    }

    Result<std::string> translate(const LanguagePair& pair, std::string_view text,
                                  std::stop_token stop) override {
        ++translate_calls;
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Cancelled", "google_mlkit"};
        }
        return "[mlkit:" + pair.source + "->" + pair.target + "] " + std::string(text);
    }
};

void manifest_parse_and_validation() {
    TempDir tmp("manifest");
    tmp.write_file("en-pl/model.bin", "weights");
    tmp.write_file("en-pl/vocab.spm", "vocab");
    tmp.write_file("en-pl/lex.bin", "shortlist");
    const auto manifest_file = tmp.write_file("manifest.ini", R"(
# Mozilla Bergamot local model bundle
[model.en-pl-tiny]
engine = bergamot
version = 1.2.0
pairs = EN->PL
model = en-pl/model.bin
vocab = en-pl/vocab.spm
shortlist = en-pl/lex.bin
resident_memory_bytes = 33554432
workspace_memory_bytes = 16777216
max_concurrency = 2
max_input_bytes = 4096
)");

    auto loaded = ModelManifest::load_from_file(manifest_file);
    CHECK(loaded);
    CHECK(loaded.value().size() == 1);
    const auto* entry = loaded.value().find_for_pair("bergamot", {"en", "pl"});
    CHECK(entry != nullptr);
    CHECK(entry->model_id == "en-pl-tiny");
    CHECK(entry->version == "1.2.0");
    CHECK(entry->resident_memory_bytes == 33554432U);
    CHECK(entry->max_concurrency == 2U);
    CHECK(entry->max_input_bytes == 4096U);
    CHECK(ModelManifest::validate_artifacts_exist(*entry));

    // Invalid manifest cases
    expect_error(ModelManifest::parse("orphan = value"), TranslationErrorCode::invalid_argument);
    expect_error(ModelManifest::parse("[model.a]\nengine = bergamot\nversion = 1\npairs = en->en"),
                 TranslationErrorCode::invalid_argument);
    expect_error(ModelManifest::parse("\xC0\xAF"), TranslationErrorCode::invalid_utf8);
    expect_error(ModelManifest::load_from_file(tmp.path / "missing.ini"),
                 TranslationErrorCode::model_not_found);
}

void bergamot_lifecycle_and_translation() {
    TempDir tmp("bergamot_ok");
    const auto model_bin = tmp.write_file("en-pl/model.bin", "weights");
    tmp.write_file("en-pl/vocab.spm", "vocab");
    tmp.write_file("pl-en/model.bin", "weights2");
    tmp.write_file("pl-en/vocab.spm", "vocab2");
    const auto manifest_path = tmp.write_file("models.manifest", R"(
[model.en-pl]
engine = bergamot
version = 2.0
pairs = en->pl
model = en-pl/model.bin
vocab = en-pl/vocab.spm

[model.pl-en]
engine = bergamot
version = 2.0
pairs = pl->en
model = pl-en/model.bin
vocab = pl-en/vocab.spm
)");

    auto runtime = std::make_shared<FakeBergamotRuntime>();
    BergamotEngineConfig cfg;
    cfg.manifest_path = manifest_path;
    cfg.runtime_config.workspace_mb = 32;

    auto engine_res = BergamotEngine::create(cfg, runtime);
    CHECK(engine_res);
    auto engine = std::move(engine_res).value();
    CHECK(engine->descriptor().engine_id == "bergamot");
    CHECK(engine->supports({"en", "pl"}));
    CHECK(!engine->supports({"en", "de"}));

    auto cache = std::make_shared<TranslationCache>();
    Translator translator(engine, {}, {}, cache);

    const auto r1 = translator.translate({"Hello world", {"en", "pl"}});
    CHECK(r1);
    CHECK(r1.value().engine_id == "bergamot");
    CHECK(r1.value().model_id == "en-pl");
    CHECK(r1.value().model_version == "2.0");
    CHECK(r1.value().text == "[bergamot:en-pl:en->pl] Hello world");
    CHECK(runtime->last_model_file == model_bin);
    CHECK(runtime->last_workspace_mb == 32U);
    CHECK(runtime->loads == 1);

    // Cache hit avoids calling runtime again
    const auto r2 = translator.translate({"Hello world", {"en", "pl"}});
    CHECK(r2 && r2.value().from_cache);
    CHECK(runtime->calls == 1);

    // Streaming with Bergamot engine
    auto stream = translator.create_stream({"pl", "en"}).value();
    auto s1 = stream.push("Cześć. ");
    CHECK(s1 && s1.value().size() == 1);
    CHECK(s1.value()[0].text == "[bergamot:pl-en:pl->en] Cześć.");
    CHECK(stream.finish());
    CHECK(runtime->loads == 2);
}

void bergamot_errors_and_cancellation() {
    TempDir tmp("bergamot_err");
    const auto manifest_path = tmp.write_file("models.manifest", R"(
[model.en-pl]
engine = bergamot
version = 1.0
pairs = en->pl
model = en-pl/missing.bin
vocab = en-pl/vocab.spm
)");

    // Missing model artifact on disk fails with model_not_found
    auto runtime = std::make_shared<FakeBergamotRuntime>();
    BergamotEngineConfig cfg;
    cfg.manifest_path = manifest_path;
    auto engine = BergamotEngine::create(cfg, runtime).value();
    Translator translator(engine);
    expect_error(translator.translate({"Hello", {"en", "pl"}}),
                 TranslationErrorCode::model_not_found);
    CHECK(runtime->loads == 0);

    // Create missing files, test exception mapping & cancellation
    tmp.write_file("en-pl/missing.bin", "w");
    tmp.write_file("en-pl/vocab.spm", "v");

    runtime->throw_on_load = true;
    expect_error(translator.translate({"Hello", {"en", "pl"}}),
                 TranslationErrorCode::model_load_failed);
    runtime->throw_on_load = false;

    runtime->throw_on_translate = true;
    expect_error(translator.translate({"Hello", {"en", "pl"}}),
                 TranslationErrorCode::internal_error);
    runtime->throw_on_translate = false;

#ifndef BREEZLY_HAS_BERGAMOT_SDK
    // Default unlinked native runtime returns engine_unavailable cleanly
    CHECK(!is_native_bergamot_available());
    auto unlinked = BergamotEngine::create(cfg).value();
    expect_error(Translator(unlinked).translate({"Hello", {"en", "pl"}}),
                 TranslationErrorCode::engine_unavailable);
#else
    // Linked native runtime rejects dummy non-Marian weight files cleanly as model_load_failed
    CHECK(is_native_bergamot_available());
    auto native_eng = BergamotEngine::create(cfg).value();
    expect_error(Translator(native_eng).translate({"Hello", {"en", "pl"}}),
                 TranslationErrorCode::model_load_failed);
#endif

    // Pre-cancelled stop token
    std::stop_source stop;
    stop.request_stop();
    expect_error(translator.translate({"Hello", {"en", "pl"}}, stop.get_token()),
                 TranslationErrorCode::cancelled);
}

void mlkit_offline_and_download_policy() {
    auto bridge = std::make_shared<FakeMlKitBridge>();

    // Offline-first default: not downloaded -> model_not_found without triggering download
    auto offline_engine = MlKitEngine::create(bridge).value();
    Translator offline_translator(offline_engine);
    expect_error(offline_translator.translate({"Hello", {"en-US", "pl"}}),
                 TranslationErrorCode::model_not_found);
    CHECK(bridge->download_calls == 0);

    // On-demand Wi-Fi download policy
    MlKitEngineConfig dl_cfg;
    dl_cfg.download_policy = MlKitDownloadPolicy::download_on_demand_wifi_only;
    auto online_engine = MlKitEngine::create(bridge, dl_cfg).value();
    Translator translator(online_engine);

    auto glossary = std::make_shared<Glossary>(LanguagePair{"en-US", "pl"});
    CHECK(glossary->add_rule("Mana", "ManaPL"));
    TranslationOptions opts;
    opts.glossary = glossary;
    opts.placeholder_protection = PlaceholderProtectionOptions{};

    const auto res = translator.translate({"Use Mana {hero}", {"en-US", "pl"}, opts});
    CHECK(res);
    CHECK(res.value().engine_id == "google_mlkit");
    CHECK(res.value().model_id == "mlkit-en-pl");
    CHECK(res.value().text == "[mlkit:en->pl] Use ManaPL {hero}");
    CHECK(bridge->download_calls == 1);
    CHECK(bridge->last_policy == MlKitDownloadPolicy::download_on_demand_wifi_only);

    // Now downloaded -> offline engine also succeeds with zero extra downloads
    const auto res_offline = offline_translator.translate({"Hello", {"en-US", "pl"}});
    CHECK(res_offline && res_offline.value().text == "[mlkit:en->pl] Hello");
    CHECK(bridge->download_calls == 1);

    // Unsupported language fails cleanly
    expect_error(translator.translate({"Hello", {"en", "ja"}}),
                 TranslationErrorCode::unsupported_language_pair);
}

struct CMlKitCtx {
    bool downloaded = false;
    int destroyed = 0;
    int downloads = 0;
};

bool c_mlkit_supports(void*, const char* code) {
    return std::strcmp(code, "en") == 0 || std::strcmp(code, "pl") == 0;
}

int c_mlkit_status(void* user_data, const char*, const char*) {
    auto* ctx = static_cast<CMlKitCtx*>(user_data);
    return ctx->downloaded ? 0 : 1;
}

int c_mlkit_download(void* user_data, const char*, const char*, bool) {
    auto* ctx = static_cast<CMlKitCtx*>(user_data);
    ++ctx->downloads;
    ctx->downloaded = true;
    return 0;
}

int c_mlkit_translate(void*, const char*, const char*, const char* text, size_t text_len,
                      char* out_buf, size_t out_cap, size_t* out_written) {
    // Emit a string larger than initial capacity to exercise retry growth path
    std::string output = "CBRIDGE:" + std::string(text, text_len) + std::string(120, '!');
    *out_written = output.size();
    if (!out_buf || out_cap <= output.size()) {
        return -2;
    }
    std::memcpy(out_buf, output.data(), output.size() + 1);
    return 0;
}

void c_mlkit_destroy(void* user_data) {
    auto* ctx = static_cast<CMlKitCtx*>(user_data);
    ++ctx->destroyed;
}

void mlkit_c_bridge_and_cancellation() {
    CMlKitCtx ctx;
    {
        MlKitCBridgeVtable vtable;
        vtable.supports_language = c_mlkit_supports;
        vtable.model_status = c_mlkit_status;
        vtable.ensure_downloaded = c_mlkit_download;
        vtable.translate = c_mlkit_translate;
        vtable.destroy_user_data = c_mlkit_destroy;
        vtable.user_data = &ctx;

        auto bridge = make_c_mlkit_bridge(vtable);
        CHECK(bridge);
        MlKitEngineConfig cfg;
        cfg.download_policy = MlKitDownloadPolicy::download_on_demand_any_network;
        auto engine = MlKitEngine::create(std::move(bridge).value(), cfg).value();
        Translator translator(engine);

        const auto res = translator.translate({"Hi", {"en", "pl"}});
        CHECK(res);
        CHECK(ctx.downloads == 1);
        CHECK(res.value().text == "CBRIDGE:Hi" + std::string(120, '!'));

        std::stop_source stop;
        stop.request_stop();
        expect_error(translator.translate({"Hi", {"en", "pl"}}, stop.get_token()),
                     TranslationErrorCode::cancelled);
    }
    CHECK(ctx.destroyed == 1);
}

int c_mlkit_overflow_translate(void*, const char*, const char*, const char*, size_t, char*, size_t,
                               size_t* out_written) {
    *out_written = std::numeric_limits<size_t>::max();
    return -2;
}

void mlkit_c_bridge_overflow_rejection() {
    CMlKitCtx ctx;
    ctx.downloaded = true;
    MlKitCBridgeVtable vtable;
    vtable.supports_language = c_mlkit_supports;
    vtable.model_status = c_mlkit_status;
    vtable.translate = c_mlkit_overflow_translate;
    vtable.user_data = &ctx;

    auto bridge = make_c_mlkit_bridge(vtable).value();
    auto engine = MlKitEngine::create(std::move(bridge)).value();
    Translator translator(engine);
    expect_error(translator.translate({"Hi", {"en", "pl"}}),
                 TranslationErrorCode::translation_failed);
}

void mlkit_custom_id_and_manifest_hardening() {
    // Script preservation in to_mlkit_language_code()
    CHECK(to_mlkit_language_code("en-US") == "en");
    CHECK(to_mlkit_language_code("zh-Hant-TW") == "zh-Hant");
    CHECK(to_mlkit_language_code("zh-Hans") == "zh");
    CHECK(to_mlkit_language_code("zh-Hans-CN") == "zh");

    // Custom engine_id is preserved on C bridge errors instead of hardcoded "google_mlkit"
    CMlKitCtx ctx;
    ctx.downloaded = false;
    MlKitCBridgeVtable vtable;
    vtable.supports_language = c_mlkit_supports;
    vtable.model_status = c_mlkit_status;
    vtable.translate = c_mlkit_translate;
    vtable.user_data = &ctx;

    auto bridge = make_c_mlkit_bridge(vtable).value();
    MlKitEngineConfig cfg;
    cfg.engine_id = "custom-mlkit";
    cfg.download_policy = MlKitDownloadPolicy::download_on_demand_wifi_only;
    auto engine = MlKitEngine::create(std::move(bridge), cfg).value();
    Translator translator(engine);
    const auto err_res = translator.translate({"Hi", {"en", "pl"}});
    CHECK(!err_res);
    CHECK(err_res.error().code == TranslationErrorCode::engine_unavailable);
    CHECK(err_res.error().engine_id == "custom-mlkit");

    // Manifest security & validation checks: path traversal and max_input_bytes = 0 rejected
    expect_error(
        ModelManifest::parse(
            "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nmodel = ../secret.bin\n",
            "/tmp/models"),
        TranslationErrorCode::invalid_argument);
    expect_error(
        ModelManifest::parse(
            "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nmax_input_bytes = 0\n"),
        TranslationErrorCode::invalid_argument);
}

void mlkit_statuses_and_manifest_dups() {
    // Manifest duplicate model ID + version rejected
    expect_error(
        ModelManifest::parse("[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                             "[model.m]\nengine = bergamot\nversion = 1\npairs = pl->en\n"),
        TranslationErrorCode::invalid_argument);

    // ML Kit C bridge returning downloading (2) and unavailable (3) statuses
    int status_code = 2;
    MlKitCBridgeVtable vtable;
    vtable.supports_language = c_mlkit_supports;
    vtable.model_status = [](void* ud, const char*, const char*) -> int {
        return *static_cast<int*>(ud);
    };
    vtable.translate = c_mlkit_translate;
    vtable.user_data = &status_code;

    auto bridge = make_c_mlkit_bridge(vtable).value();
    auto engine = MlKitEngine::create(std::move(bridge)).value();
    Translator translator(engine);
    // downloading + require_downloaded -> resource_busy
    expect_error(translator.translate({"Hi", {"en", "pl"}}), TranslationErrorCode::resource_busy);

    // unavailable -> unsupported_language_pair
    status_code = 3;
    expect_error(translator.translate({"Hi", {"en", "pl"}}),
                 TranslationErrorCode::unsupported_language_pair);
}

void manifest_trailing_slash_dot_and_cwd() {
    const std::string valid_manifest =
        "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nmodel = en-pl/model.bin\nvocab "
        "= en-pl/vocab.spm\n";
    const std::string escape_manifest =
        "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nmodel = ../escape.bin\nvocab = "
        "en-pl/vocab.spm\n";
    const std::string abs_manifest =
        "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nmodel = /etc/passwd\nvocab = "
        "en-pl/vocab.spm\n";

    // Trailing slash base_dir must accept valid relative paths and reject traversal
    CHECK(ModelManifest::parse(valid_manifest, "/tmp/models/"));
    expect_error(ModelManifest::parse(escape_manifest, "/tmp/models/"),
                 TranslationErrorCode::invalid_argument);

    // "." base_dir must accept valid relative paths and reject traversal
    CHECK(ModelManifest::parse(valid_manifest, "."));
    expect_error(ModelManifest::parse(escape_manifest, "."),
                 TranslationErrorCode::invalid_argument);

    // Bare filename in load_from_file("manifest.ini") must enforce containment relative to CWD
    TempDir tmp("cwd_manifest");
    tmp.write_file("valid.ini", valid_manifest);
    tmp.write_file("escape.ini", escape_manifest);
    tmp.write_file("abs.ini", abs_manifest);

    struct CwdGuard {
        std::filesystem::path prev;
        explicit CwdGuard(const std::filesystem::path& next)
            : prev(std::filesystem::current_path()) {
            std::filesystem::current_path(next);
        }
        ~CwdGuard() {
            std::error_code ec;
            std::filesystem::current_path(prev, ec);
        }
    };
    {
        CwdGuard guard(tmp.path);
        CHECK(ModelManifest::load_from_file("valid.ini"));
        expect_error(ModelManifest::load_from_file("escape.ini"),
                     TranslationErrorCode::invalid_argument);
        expect_error(ModelManifest::load_from_file("abs.ini"),
                     TranslationErrorCode::invalid_argument);
    }
}

void concurrent_load_cancellation_no_deadlock() {
    // Regression for BRZ-22 / AUD2-002: when Thread A finishes loading and Thread B is cancelled
    // simultaneously, Thread C waiting on load_cv_ must wake up and succeed without deadlocking.
    class BlockingRuntime final : public IBergamotRuntime {
       public:
        std::mutex m;
        std::condition_variable cv;
        bool in_first_load = false;
        bool release_first_load = false;
        std::atomic<int> load_count{0};

        bool is_available() const noexcept override {
            return true;
        }

        Result<std::unique_ptr<IBergamotModelSession>> load_session(const ModelPackageEntry& pkg,
                                                                    const BergamotRuntimeConfig&,
                                                                    std::stop_token stop) override {
            const int n = load_count.fetch_add(1);
            if (n == 0) {
                std::unique_lock lk(m);
                in_first_load = true;
                cv.notify_all();
                cv.wait(lk, [&] { return release_first_load; });
            }
            if (stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Cancelled", "bergamot"};
            }
            return std::unique_ptr<IBergamotModelSession>(
                std::make_unique<FakeBergamotSession>(pkg.model_id, dummy_calls_, false));
        }

       private:
        std::atomic<int> dummy_calls_{0};
    };

    const std::string manifest_str =
        "[model.en-pl]\nengine = bergamot\nversion = 1\npairs = en->pl\n";
    auto manifest = ModelManifest::parse(manifest_str).value();
    auto runtime = std::make_shared<BlockingRuntime>();

    BergamotEngineConfig cfg;
    cfg.manifest = std::move(manifest);
    cfg.validate_files_on_load = false;
    auto engine = BergamotEngine::create(cfg, runtime).value();
    const auto desc = engine->resolve_model({"en", "pl"}).value();

    auto t_a = std::async(std::launch::async, [&] { return engine->load_model(desc); });
    {
        std::unique_lock lk(runtime->m);
        runtime->cv.wait(lk, [&] { return runtime->in_first_load; });
    }

    std::stop_source cancel_b;
    auto t_b = std::async(std::launch::async,
                          [&] { return engine->load_model(desc, cancel_b.get_token()); });
    auto t_c = std::async(std::launch::async, [&] { return engine->load_model(desc); });

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    // Cancel B and release A at the same time to stress lost-wakeup races.
    cancel_b.request_stop();
    {
        std::lock_guard lk(runtime->m);
        runtime->release_first_load = true;
    }
    runtime->cv.notify_all();

    CHECK(t_a.get());
    auto res_b = t_b.get();
    (void)res_b;  // May be cancelled or ok depending on scheduling
    CHECK(t_c.get());
}

void manifest_symlink_escape_rejected() {
    // Reject "." as an artifact path at parse time
    expect_error(
        ModelManifest::parse(
            "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nmodel = .\nvocab = v.spm\n",
            "/tmp/models"),
        TranslationErrorCode::invalid_argument);

    // Symlink inside manifest base_dir pointing outside base_dir must be rejected on validation
    TempDir outer("manifest_sym_outer");
    const auto secret = outer.write_file("secret.bin", "topsecret");
    TempDir bundle("manifest_sym_bundle");
    bundle.write_file("en-pl/vocab.spm", "vocab");
    std::filesystem::create_directories(bundle.path / "en-pl");
    std::error_code sym_ec;
    std::filesystem::create_symlink(secret, bundle.path / "en-pl/model.bin", sym_ec);
    if (!sym_ec) {
        const auto mpath =
            bundle.write_file("manifest.ini",
                              "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                              "model = en-pl/model.bin\nvocab = en-pl/vocab.spm\n");
        auto loaded = ModelManifest::load_from_file(mpath);
        CHECK(loaded);
        const auto* entry = loaded.value().find_for_pair("bergamot", {"en", "pl"});
        CHECK(entry != nullptr);
        expect_error(ModelManifest::validate_artifacts_exist(*entry),
                     TranslationErrorCode::invalid_argument);
    }

    // Valid internal symlink inside base_dir must succeed, and directory symlink escape must fail.
    TempDir bundle2("manifest_sym_internal");
    const auto real_model = bundle2.write_file("real/model.bin", "weights");
    bundle2.write_file("real/vocab.spm", "vocab");
    std::filesystem::create_directories(bundle2.path / "links");
    std::error_code sym_ec2;
    std::filesystem::create_symlink(real_model, bundle2.path / "links/m.bin", sym_ec2);
    if (!sym_ec2) {
        const auto mpath =
            bundle2.write_file("manifest.ini",
                               "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                               "model = links/m.bin\nvocab = real/vocab.spm\n");
        auto loaded = ModelManifest::load_from_file(mpath);
        CHECK(loaded);
        const auto* entry = loaded.value().find_for_pair("bergamot", {"en", "pl"});
        CHECK(entry != nullptr && ModelManifest::validate_artifacts_exist(*entry));
    }

    std::error_code sym_ec3;
    std::filesystem::create_symlink(outer.path, bundle2.path / "escape_dir", sym_ec3);
    if (!sym_ec3) {
        const auto mpath =
            bundle2.write_file("dir_escape.ini",
                               "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                               "model = escape_dir/secret.bin\nvocab = real/vocab.spm\n");
        auto loaded = ModelManifest::load_from_file(mpath);
        CHECK(loaded);
        const auto* entry = loaded.value().find_for_pair("bergamot", {"en", "pl"});
        CHECK(entry != nullptr);
        expect_error(ModelManifest::validate_artifacts_exist(*entry),
                     TranslationErrorCode::invalid_argument);
    }

    // Bare filename loaded from CWD must remain valid even after process changes CWD.
    struct CwdRestorer {
        std::filesystem::path prev = std::filesystem::current_path();
        ~CwdRestorer() {
            std::error_code ec;
            std::filesystem::current_path(prev, ec);
        }
    };
    {
        CwdRestorer restore_cwd;
        bundle2.write_file("cwd_rel.ini",
                           "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                           "model = real/model.bin\nvocab = real/vocab.spm\n");
        std::filesystem::current_path(bundle2.path);
        auto loaded = ModelManifest::load_from_file("cwd_rel.ini");
        CHECK(loaded);
        std::filesystem::current_path(outer.path);
        const auto* entry = loaded.value().find_for_pair("bergamot", {"en", "pl"});
        CHECK(entry != nullptr && ModelManifest::validate_artifacts_exist(*entry));
    }
}

void bergamot_config_builder_and_native_flag() {
    // Precision auto-detection
    CHECK(detect_bergamot_gemm_precision("en-pl/model.enpl.intgemm.alphas.bin") ==
          "int8shiftAlphaAll");
    CHECK(detect_bergamot_gemm_precision("en-pl/model.enpl.intgemm.bin") == "int8shiftAll");
    CHECK(detect_bergamot_gemm_precision("en-pl/model.enpl.npz").empty());
    CHECK(is_valid_bergamot_gemm_precision("int8shiftAlphaAll"));
    CHECK(!is_valid_bergamot_gemm_precision("int8\nbeam-size: 9"));

    // Shared SentencePiece vocab is duplicated to [vocab, vocab] and shortlist + html alignment
    // are emitted properly.
    ModelPackageEntry entry;
    entry.model_id = "en-pl";
    entry.engine_id = "bergamot";
    entry.version = "1.0";
    entry.supported_pairs = {{"en", "pl"}};
    entry.artifacts.model_file = "/opt/models/en-pl/model.enpl.intgemm.alphas.bin";
    entry.artifacts.vocab_files = {"/opt/models/en-pl/vocab.enpl.spm"};
    entry.artifacts.shortlist_file = "/opt/models/en-pl/lex.50.50.enpl.s2t.bin";

    BergamotRuntimeConfig rcfg;
    rcfg.workspace_mb = 48;
    rcfg.beam_size = 2;
    rcfg.mini_batch_words = 512;
    rcfg.html_mode = true;

    const auto yaml_res = build_bergamot_marian_yaml(entry, rcfg);
    CHECK(yaml_res);
    const std::string& yaml = yaml_res.value();
    CHECK(yaml.find("\"/opt/models/en-pl/model.enpl.intgemm.alphas.bin\"") != std::string::npos);
    const std::size_t first_vocab = yaml.find("\"/opt/models/en-pl/vocab.enpl.spm\"");
    CHECK(first_vocab != std::string::npos);
    CHECK(yaml.find("\"/opt/models/en-pl/vocab.enpl.spm\"", first_vocab + 1) != std::string::npos);
    CHECK(yaml.find("\"/opt/models/en-pl/lex.50.50.enpl.s2t.bin\"") != std::string::npos);
    CHECK(yaml.find("beam-size: 2") != std::string::npos);
    CHECK(yaml.find("workspace: 48") != std::string::npos);
    CHECK(yaml.find("mini-batch-words: 512") != std::string::npos);
    // Verify classic numeric formatting (>= 1000 never emits locale thousands separators).
    BergamotRuntimeConfig rcfg_large = rcfg;
    rcfg_large.mini_batch_words = 1024;
    const auto yaml_large = build_bergamot_marian_yaml(entry, rcfg_large);
    CHECK(yaml_large && yaml_large.value().find("mini-batch-words: 1024\n") != std::string::npos);
    CHECK(yaml.find("gemm-precision: int8shiftAlphaAll") != std::string::npos);
    CHECK(yaml.find("alignment: soft") != std::string::npos);

    // Explicit dual vocab files are preserved without duplication, and explicit gemm_precision
    // overrides auto-detection.
    entry.artifacts.vocab_files = {"/opt/models/src.spm", "/opt/models/trg.spm"};
    entry.artifacts.shortlist_file.reset();
    rcfg.gemm_precision = "float32";
    rcfg.html_mode = false;
    const auto yaml_dual = build_bergamot_marian_yaml(entry, rcfg);
    CHECK(yaml_dual);
    CHECK(yaml_dual.value().find("\"/opt/models/src.spm\"") != std::string::npos);
    CHECK(yaml_dual.value().find("\"/opt/models/trg.spm\"") != std::string::npos);
    CHECK(yaml_dual.value().find("shortlist:") == std::string::npos);
    CHECK(yaml_dual.value().find("gemm-precision: float32") != std::string::npos);
    CHECK(yaml_dual.value().find("alignment: soft") == std::string::npos);

    // YAML escaping of quotes and rejection of control characters / invalid gemm_precision
    entry.artifacts.model_file = "/tmp/dir\"quoted/model.bin";
    const auto yaml_esc = build_bergamot_marian_yaml(entry, rcfg);
    CHECK(yaml_esc && yaml_esc.value().find("\\\"quoted") != std::string::npos);

    entry.artifacts.model_file = "/tmp/bad\nline/model.bin";
    expect_error(build_bergamot_marian_yaml(entry, rcfg), TranslationErrorCode::invalid_argument);

    entry.artifacts.model_file = "/tmp/ok/model.bin";
    rcfg.gemm_precision = "bad;value";
    expect_error(build_bergamot_marian_yaml(entry, rcfg), TranslationErrorCode::invalid_argument);

    // BergamotEngine::create rejects invalid gemm_precision and zero mini_batch_words
    BergamotEngineConfig bad_cfg;
    bad_cfg.manifest =
        ModelManifest::parse("[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n").value();
    bad_cfg.runtime_config.gemm_precision = "invalid space";
    expect_error(BergamotEngine::create(bad_cfg), TranslationErrorCode::invalid_argument);

    bad_cfg.runtime_config.gemm_precision.clear();
    bad_cfg.runtime_config.mini_batch_words = 0;
    expect_error(BergamotEngine::create(bad_cfg), TranslationErrorCode::invalid_argument);

    // Runtime reporting is_available() == false fails fast without calling load_session()
    class UnavailableRuntime final : public IBergamotRuntime {
       public:
        std::atomic<int> load_calls{0};
        bool is_available() const noexcept override {
            return false;
        }
        Result<std::unique_ptr<IBergamotModelSession>> load_session(const ModelPackageEntry&,
                                                                    const BergamotRuntimeConfig&,
                                                                    std::stop_token) override {
            ++load_calls;
            return TranslationError{TranslationErrorCode::internal_error, "should not be called",
                                    "bergamot"};
        }
    };
    auto unavail = std::make_shared<UnavailableRuntime>();
    BergamotEngineConfig ok_cfg;
    ok_cfg.manifest =
        ModelManifest::parse("[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n").value();
    ok_cfg.validate_files_on_load = false;
    auto eng = BergamotEngine::create(ok_cfg, unavail).value();
    expect_error(Translator(eng).translate({"Hello", {"en", "pl"}}),
                 TranslationErrorCode::engine_unavailable);
    CHECK(unavail->load_calls == 0);
}

void mlkit_c_bridge_utf8_and_error_paths() {
    struct BridgeState {
        int status_rc = 0;
        int download_rc = 0;
        int translate_rc = 0;
    } state;

    MlKitCBridgeVtable vtable;
    vtable.supports_language = [](void*, const char* code) -> bool {
        return std::strcmp(code, "en") == 0 || std::strcmp(code, "pl") == 0 ||
               std::strcmp(code, "zh-Hant") == 0;
    };
    vtable.model_status = [](void* ud, const char*, const char*) -> int {
        return static_cast<BridgeState*>(ud)->status_rc;
    };
    vtable.ensure_downloaded = [](void* ud, const char*, const char*, bool) -> int {
        auto* s = static_cast<BridgeState*>(ud);
        if (s->download_rc == 0) {
            s->status_rc = 0;
        }
        return s->download_rc;
    };
    vtable.translate = [](void* ud, const char*, const char*, const char* text, size_t text_len,
                          char* out_buf, size_t out_cap, size_t* out_written) -> int {
        auto* s = static_cast<BridgeState*>(ud);
        if (s->translate_rc != 0) {
            return s->translate_rc;
        }
        // Echo multi-byte UTF-8 (including 4-byte emoji + Polish diacritics + CJK)
        std::string output =
            "\xF0\x9F\x8E\xAE " + std::string(text, text_len) + " \xC5\xBB\xC3\xB3\xC5\x82\xC4\x87";
        *out_written = output.size();
        if (!out_buf || out_cap <= output.size()) {
            return -2;
        }
        std::memcpy(out_buf, output.data(), output.size() + 1);
        return 0;
    };
    vtable.user_data = &state;

    MlKitEngineConfig cfg;
    cfg.download_policy = MlKitDownloadPolicy::download_on_demand_wifi_only;
    auto bridge = make_c_mlkit_bridge(vtable).value();
    auto engine = MlKitEngine::create(std::move(bridge), cfg).value();
    Translator translator(engine);

    // 1. 4-byte supplementary UTF-8 (emoji + Polish + CJK) round-trip through C bridge
    const std::string payload = "Hero \xF0\x9F\x94\xA5 \xE5\x8B\x87\xE8\x80\x85";
    const auto ok_res = translator.translate({payload, {"en", "pl"}});
    CHECK(ok_res);
    CHECK(ok_res.value().text ==
          "\xF0\x9F\x8E\xAE " + payload + " \xC5\xBB\xC3\xB3\xC5\x82\xC4\x87");

    // 2. Negative status error propagates cleanly as model_load_failed
    //    (e.g. main-thread guard or JNI exception while querying model availability)
    state.status_rc = -1;
    expect_error(translator.translate({"Hi", {"en", "zh-Hant"}}),
                 TranslationErrorCode::model_load_failed);

    // 3. Negative download error propagates cleanly as model_load_failed
    state.status_rc = 1;
    state.download_rc = -1;
    expect_error(translator.translate({"Hi", {"en", "zh-Hant"}}),
                 TranslationErrorCode::model_load_failed);

    // 4. Negative translate error propagates cleanly as translation_failed
    state.status_rc = 0;
    state.download_rc = 0;
    state.translate_rc = -1;
    expect_error(translator.translate({"Hi", {"en", "pl"}}),
                 TranslationErrorCode::translation_failed);
}

void audit_pack3_manifest_bergamot_and_mlkit_hardening() {
    // AUD-20: '|' in engine_id/model_id must not falsely collide in seen_ids
    {
        const std::string pipe_manifest =
            "[model.c]\nengine = a|b\nversion = 1\npairs = en->pl\n"
            "[model.b|c]\nengine = a\nversion = 1\npairs = pl->en\n";
        auto parsed = ModelManifest::parse(pipe_manifest);
        CHECK(parsed && parsed.value().entries().size() == 2);
    }

    // AUD-20: duplicate INI keys in the same section must be rejected
    {
        const std::string dup_key =
            "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
            "model = a.bin\nmodel = b.bin\n";
        expect_error(ModelManifest::parse(dup_key), TranslationErrorCode::invalid_argument);
    }

    // M9: control characters / embedded NUL in manifest fields rejected
    {
        std::string nul_manifest = "[model.m]\nengine = berg";
        nul_manifest.push_back('\0');
        nul_manifest += "amot\nversion = 1\npairs = en->pl\n";
        expect_error(ModelManifest::parse(nul_manifest), TranslationErrorCode::invalid_argument);
    }

    // AUD-27: detect_bergamot_gemm_precision distinguishes intgemm16 from int8 intgemm
    CHECK(detect_bergamot_gemm_precision("en-pl/model.enpl.intgemm16.bin") == "int16");

    // AUD-06: external config_file in manifest rejected unless allow_external_config_file=true
    {
        auto manifest = ModelManifest::parse(
                            "[model.ext]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                            "model = model.bin\nvocab = vocab.spm\nconfig = custom.yml\n")
                            .value();
        auto runtime = std::make_shared<FakeBergamotRuntime>();

        BergamotEngineConfig default_cfg;
        default_cfg.manifest = manifest;
        default_cfg.validate_files_on_load = false;
        auto eng_default = BergamotEngine::create(default_cfg, runtime).value();
        auto desc = eng_default->resolve_model({"en", "pl"}).value();
        expect_error(eng_default->load_model(desc), TranslationErrorCode::invalid_argument);

        BergamotEngineConfig opt_in_cfg;
        opt_in_cfg.manifest = manifest;
        opt_in_cfg.validate_files_on_load = false;
        opt_in_cfg.runtime_config.allow_external_config_file = true;
        auto eng_opt_in = BergamotEngine::create(opt_in_cfg, runtime).value();
        auto loaded = eng_opt_in->load_model(desc);
        CHECK(loaded);
    }

    // AUD-17: MlKitEngine::create rejects max_input_bytes == 0
    {
        auto bridge = std::make_shared<FakeMlKitBridge>();
        MlKitEngineConfig bad_cfg;
        bad_cfg.max_input_bytes = 0;
        expect_error(MlKitEngine::create(bridge, bad_cfg), TranslationErrorCode::invalid_argument);
    }

    // AUD-08: canonicalize_language keeps MlKitEngine::supports() consistent with model_status()
    {
        class CanonicalChineseBridge final : public IMlKitPlatformBridge {
           public:
            std::string canonicalize_language(std::string_view code) const override {
                if (code == "zh-Hans") {
                    return "zh";
                }
                return std::string(code);
            }
            bool supports_language(std::string_view code) const override {
                return code == "en" || code == "zh";
            }
            Result<MlKitModelStatus> model_status(const LanguagePair& pair) const override {
                if (pair.source == pair.target) {
                    return MlKitModelStatus::unavailable;
                }
                return MlKitModelStatus::downloaded;
            }
            Result<std::monostate> ensure_model_downloaded(const LanguagePair&, MlKitDownloadPolicy,
                                                           std::stop_token) override {
                return std::monostate{};
            }
            Result<std::string> translate(const LanguagePair&, std::string_view text,
                                          std::stop_token) override {
                return std::string(text);
            }
        };
        auto eng = MlKitEngine::create(std::make_shared<CanonicalChineseBridge>()).value();
        CHECK(!eng->supports({"zh-Hans", "zh-Hant"}));
        CHECK(!eng->supports({"en", "zh-Hant"}));
        CHECK(!eng->supports({"zh", "zh-Hans"}));
        CHECK(eng->supports({"en", "zh-Hans"}));
    }

    // AUD-16: C ML Kit bridge rejects callback reporting written == out_cap (no space for NUL)
    {
        MlKitCBridgeVtable vt{};
        vt.supports_language = [](void*, const char*) -> bool { return true; };
        vt.model_status = [](void*, const char*, const char*) -> int { return 0; };
        vt.translate = [](void*, const char*, const char*, const char*, size_t, char*,
                          size_t out_cap, size_t* out_written) -> int {
            *out_written = out_cap;
            return 0;
        };
        auto bridge = make_c_mlkit_bridge(vt).value();
        auto eng = MlKitEngine::create(bridge).value();
        Translator tr(eng);
        expect_error(tr.translate({"Hi", {"en", "pl"}}), TranslationErrorCode::internal_error);
    }

    // R2-02 / N5: C-callback ML Kit bridge stays consistent for zh-Hans <-> zh without override
    {
        MlKitCBridgeVtable vt{};
        vt.supports_language = [](void*, const char* code) -> bool {
            return std::strcmp(code, "en") == 0 || std::strcmp(code, "zh") == 0;
        };
        vt.model_status = [](void*, const char*, const char*) -> int { return 0; };
        vt.translate = [](void*, const char*, const char*, const char*, size_t, char*, size_t,
                          size_t*) -> int { return 0; };
        auto eng = MlKitEngine::create(make_c_mlkit_bridge(vt).value()).value();
        CHECK(!eng->supports({"zh-Hans", "zh"}));
        CHECK(!eng->supports({"zh", "zh-Hans"}));
        CHECK(!eng->supports({"en", "zh-Hant"}));
        CHECK(eng->supports({"en", "zh-Hans"}));
    }

    // N4: UTF-8 non-ASCII relative path in ModelManifest parses cleanly
    {
        auto parsed = ModelManifest::parse(
            "[model.utf8]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
            "model = żółć/model.bin\nvocab = żółć/vocab.spm\n",
            "/tmp/base");
        CHECK(parsed && parsed.value().entries().size() == 1);
    }
}

void mlkit_per_model_concurrent_loading() {
    class GatedMlKitBridge final : public IMlKitPlatformBridge {
       public:
        mutable std::mutex mu;
        std::condition_variable cv;
        bool en_pl_in_download = false;
        bool release_en_pl = false;
        std::unordered_set<std::string> downloaded;
        std::atomic<int> en_pl_downloads{0};
        std::atomic<int> en_de_downloads{0};

        bool supports_language(std::string_view code) const override {
            return code == "en" || code == "pl" || code == "de";
        }

        Result<MlKitModelStatus> model_status(const LanguagePair& pair) const override {
            std::lock_guard lk(mu);
            const std::string key = pair.source + "->" + pair.target;
            return downloaded.contains(key) ? MlKitModelStatus::downloaded
                                            : MlKitModelStatus::not_downloaded;
        }

        Result<std::monostate> ensure_model_downloaded(const LanguagePair& pair,
                                                       MlKitDownloadPolicy,
                                                       std::stop_token stop) override {
            const std::string key = pair.source + "->" + pair.target;
            if (key == "en->pl") {
                ++en_pl_downloads;
                std::unique_lock lk(mu);
                en_pl_in_download = true;
                cv.notify_all();
                cv.wait(lk, [&] { return release_en_pl; });
                if (stop.stop_requested()) {
                    return TranslationError{TranslationErrorCode::cancelled, "Cancelled",
                                            "google_mlkit"};
                }
                downloaded.insert(key);
                return std::monostate{};
            }
            ++en_de_downloads;
            {
                std::lock_guard lk(mu);
                downloaded.insert(key);
            }
            return std::monostate{};
        }

        Result<std::string> translate(const LanguagePair& pair, std::string_view text,
                                      std::stop_token) override {
            return "[" + pair.source + "->" + pair.target + "] " + std::string(text);
        }
    };

    auto bridge = std::make_shared<GatedMlKitBridge>();
    MlKitEngineConfig cfg;
    cfg.download_policy = MlKitDownloadPolicy::download_on_demand_any_network;
    auto engine = MlKitEngine::create(bridge, cfg).value();

    const auto en_pl_desc = engine->resolve_model({"en", "pl"}).value();
    const auto en_de_desc = engine->resolve_model({"en", "de"}).value();

    // Start slow en->pl load and wait until it is inside ensure_model_downloaded.
    auto t_en_pl = std::async(std::launch::async, [&] { return engine->load_model(en_pl_desc); });
    {
        std::unique_lock lk(bridge->mu);
        bridge->cv.wait(lk, [&] { return bridge->en_pl_in_download; });
    }

    // Unrelated pair (en->de) MUST NOT be blocked by en->pl's in-flight download.
    auto t_en_de = std::async(std::launch::async, [&] { return engine->load_model(en_de_desc); });
    CHECK(t_en_de.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    CHECK(t_en_de.get());
    CHECK(bridge->en_de_downloads.load() == 1);

    // Second caller for the SAME pair (en->pl) waits on per-model lock and honors stop_token.
    std::stop_source cancel_waiter;
    auto t_cancelled = std::async(std::launch::async, [&] {
        return engine->load_model(en_pl_desc, cancel_waiter.get_token());
    });
    // Third caller for en->pl waits for the first download to finish and reuses the result.
    auto t_en_pl_2 = std::async(std::launch::async, [&] { return engine->load_model(en_pl_desc); });

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    cancel_waiter.request_stop();
    CHECK(t_cancelled.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    expect_error(t_cancelled.get(), TranslationErrorCode::cancelled);

    // Release en->pl download; both active/waiting en->pl callers succeed with only 1 download.
    {
        std::lock_guard lk(bridge->mu);
        bridge->release_en_pl = true;
    }
    bridge->cv.notify_all();

    CHECK(t_en_pl.get());
    CHECK(t_en_pl_2.get());
    CHECK(bridge->en_pl_downloads.load() == 1);
}

struct CBridgeWaitState {
    std::mutex* mu = nullptr;
    std::condition_variable* cv = nullptr;
    std::atomic<int>* hits = nullptr;
    bool cancelled = false;
};

void on_c_bridge_wait_cancel(void* arg) {
    auto* ws = static_cast<CBridgeWaitState*>(arg);
    ws->hits->fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard lk(*ws->mu);
        ws->cancelled = true;
    }
    ws->cv->notify_all();
}

void mlkit_c_bridge_stop_token_propagation() {
    struct CancellableCtx {
        std::mutex mu;
        std::condition_variable cv;
        bool downloaded = false;
        bool block_download = false;
        bool block_translate = false;
        bool in_download = false;
        bool in_translate = false;
        std::atomic<int> download_cancel_hits{0};
        std::atomic<int> translate_cancel_hits{0};
    } ctx;

    MlKitCBridgeVtable vt{};
    vt.supports_language = [](void*, const char* code) -> bool {
        return std::strcmp(code, "en") == 0 || std::strcmp(code, "pl") == 0;
    };
    vt.model_status = [](void* ud, const char*, const char*) -> int {
        auto* c = static_cast<CancellableCtx*>(ud);
        std::lock_guard lk(c->mu);
        return c->downloaded ? 0 : 1;
    };
    vt.ensure_downloaded_cancellable = [](void* ud, const char*, const char*, bool,
                                          const MlKitCancelToken* cancel) -> int {
        auto* c = static_cast<CancellableCtx*>(ud);
        CBridgeWaitState ws{&c->mu, &c->cv, &c->download_cancel_hits, false};
        void* reg = (cancel && cancel->register_callback)
                        ? cancel->register_callback(cancel->ctx, &on_c_bridge_wait_cancel, &ws)
                        : nullptr;
        bool cancelled = false;
        {
            std::unique_lock lk(c->mu);
            c->in_download = true;
            c->cv.notify_all();
            if (c->block_download) {
                c->cv.wait(lk, [&] { return ws.cancelled || !c->block_download; });
            }
            cancelled = ws.cancelled;
            if (!cancelled) {
                c->downloaded = true;
            }
        }
        if (cancel && cancel->unregister_callback && reg) {
            cancel->unregister_callback(cancel->ctx, reg);
        }
        return cancelled ? kMlKitCBridgeCancelled : kMlKitCBridgeOk;
    };
    // Intentionally leave legacy `vt.translate = nullptr` to verify translate_cancellable suffices.
    vt.translate_cancellable = [](void* ud, const char*, const char*, const char* text,
                                  size_t text_len, char* out_buf, size_t out_cap,
                                  size_t* out_written, const MlKitCancelToken* cancel) -> int {
        auto* c = static_cast<CancellableCtx*>(ud);
        CBridgeWaitState ws{&c->mu, &c->cv, &c->translate_cancel_hits, false};
        void* reg = (cancel && cancel->register_callback)
                        ? cancel->register_callback(cancel->ctx, &on_c_bridge_wait_cancel, &ws)
                        : nullptr;
        bool cancelled = false;
        {
            std::unique_lock lk(c->mu);
            c->in_translate = true;
            c->cv.notify_all();
            if (c->block_translate) {
                c->cv.wait(lk, [&] { return ws.cancelled || !c->block_translate; });
            }
            cancelled = ws.cancelled;
        }
        if (cancel && cancel->unregister_callback && reg) {
            cancel->unregister_callback(cancel->ctx, reg);
        }
        if (cancelled) {
            return kMlKitCBridgeCancelled;
        }
        std::string out = "CANC:" + std::string(text, text_len) + std::string(300, '!');
        *out_written = out.size();
        if (!out_buf || out_cap <= out.size()) {
            return kMlKitCBridgeBufferTooSmall;
        }
        std::memcpy(out_buf, out.data(), out.size() + 1);
        return kMlKitCBridgeOk;
    };
    vt.user_data = &ctx;

    MlKitEngineConfig cfg;
    cfg.download_policy = MlKitDownloadPolicy::download_on_demand_any_network;
    auto bridge = make_c_mlkit_bridge(vt);
    CHECK(bridge);
    auto engine = MlKitEngine::create(std::move(bridge).value(), cfg).value();
    Translator translator(engine);

    // 1. Cancel an in-flight download via std::stop_token propagation
    ctx.block_download = true;
    std::stop_source dl_stop;
    auto dl_fut = std::async(std::launch::async, [&] {
        return translator.translate({"Hello", {"en", "pl"}}, dl_stop.get_token());
    });
    {
        std::unique_lock lk(ctx.mu);
        ctx.cv.wait(lk, [&] { return ctx.in_download; });
    }
    dl_stop.request_stop();
    CHECK(dl_fut.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    expect_error(dl_fut.get(), TranslationErrorCode::cancelled);
    CHECK(ctx.download_cancel_hits.load() == 1);

    // 2. Complete download normally, then cancel an in-flight translate call
    {
        std::lock_guard lk(ctx.mu);
        ctx.block_download = false;
        ctx.block_translate = true;
    }
    std::stop_source tr_stop;
    auto tr_fut = std::async(std::launch::async, [&] {
        return translator.translate({"Hello", {"en", "pl"}}, tr_stop.get_token());
    });
    {
        std::unique_lock lk(ctx.mu);
        ctx.cv.wait(lk, [&] { return ctx.in_translate; });
    }
    tr_stop.request_stop();
    CHECK(tr_fut.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    expect_error(tr_fut.get(), TranslationErrorCode::cancelled);
    CHECK(ctx.translate_cancel_hits.load() == 1);

    // 3. Normal non-cancelled translate exercises retry growth path cleanly
    {
        std::lock_guard lk(ctx.mu);
        ctx.block_translate = false;
    }
    const auto ok = translator.translate({"Hi", {"en", "pl"}});
    CHECK(ok);
    CHECK(ok.value().text == "CANC:Hi" + std::string(300, '!'));
}

void mlkit_concurrent_load_rehash_stress() {
    // Regression for AUD-01: 40 concurrent distinct model_id loads trigger multiple rehashes of
    // MlKitEngine::loading_models_ while LoadGuard instances are live across threads.
    constexpr int kParallelPairs = 40;

    class BarrierMlKitBridge final : public IMlKitPlatformBridge {
       public:
        std::mutex mu;
        std::condition_variable cv;
        int entered = 0;

        bool supports_language(std::string_view) const override {
            return true;
        }

        Result<MlKitModelStatus> model_status(const LanguagePair&) const override {
            return MlKitModelStatus::not_downloaded;
        }

        Result<std::monostate> ensure_model_downloaded(const LanguagePair&, MlKitDownloadPolicy,
                                                       std::stop_token) override {
            std::unique_lock lk(mu);
            ++entered;
            cv.notify_all();
            cv.wait(lk, [&] { return entered >= kParallelPairs; });
            return std::monostate{};
        }

        Result<std::string> translate(const LanguagePair&, std::string_view text,
                                      std::stop_token) override {
            return std::string(text);
        }
    };

    auto bridge = std::make_shared<BarrierMlKitBridge>();
    MlKitEngineConfig cfg;
    cfg.download_policy = MlKitDownloadPolicy::download_on_demand_any_network;
    auto engine = MlKitEngine::create(bridge, cfg).value();

    std::vector<ModelDescriptor> descs;
    descs.reserve(kParallelPairs);
    for (int i = 0; i < kParallelPairs; ++i) {
        std::string target = "l";
        target.push_back(static_cast<char>('a' + (i / 26)));
        target.push_back(static_cast<char>('a' + (i % 26)));
        descs.push_back(engine->resolve_model({"en", target}).value());
    }

    std::vector<std::future<Result<std::unique_ptr<ITranslationModel>>>> futs;
    futs.reserve(kParallelPairs);
    for (int i = 0; i < kParallelPairs; ++i) {
        futs.push_back(
            std::async(std::launch::async, [&, i] { return engine->load_model(descs[i]); }));
    }
    for (auto& fut : futs) {
        CHECK(fut.get());
    }

    // Also verify case-insensitive zh-hans normalization in to_mlkit_language_code()
    CHECK(to_mlkit_language_code("zh-hans") == "zh");
    CHECK(to_mlkit_language_code("zh-hans-cn") == "zh");
}

void manifest_utf8_bom_and_internal_dotdot_rejected() {
    // UTF-8 BOM at start of manifest must be stripped cleanly
    const std::string bom_manifest =
        "\xEF\xBB\xBF[model.bom-ok]\nengine = bergamot\nversion = 1.0\npairs = en->pl\n"
        "model = en-pl/model.bin\nvocab = en-pl/vocab.spm\n";
    auto parsed = ModelManifest::parse(bom_manifest, "/tmp/models");
    CHECK(parsed && parsed.value().size() == 1);
    CHECK(parsed.value().find_by_id("bergamot", "bom-ok", "1.0") != nullptr);

    // Internal '..' segments must be rejected even if they lexically cancel back into base_dir
    expect_error(ModelManifest::parse("[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                                      "model = en-pl/../../models/secret.bin\nvocab = vocab.spm\n",
                                      "/tmp/models"),
                 TranslationErrorCode::invalid_argument);
    expect_error(ModelManifest::parse("[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                                      "model = sub/../model.bin\nvocab = vocab.spm\n",
                                      "/tmp/models"),
                 TranslationErrorCode::invalid_argument);

    // Section headers containing stray brackets must be rejected
    expect_error(
        ModelManifest::parse("[model.a] [b]\nengine = bergamot\nversion = 1\npairs = en->pl\n"),
        TranslationErrorCode::invalid_argument);

    // Empty CSV lists and empty interior CSV items (e.g. "vocab = a.spm, , b.spm") must be
    // rejected.
    expect_error(ModelManifest::parse(
                     "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nvocab = ,\n"),
                 TranslationErrorCode::invalid_argument);
    expect_error(ModelManifest::parse(
                     "[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\nextra = , ,\n"),
                 TranslationErrorCode::invalid_argument);
    expect_error(ModelManifest::parse("[model.m]\nengine = bergamot\nversion = 1\npairs = en->pl\n"
                                      "vocab = a.spm, , b.spm\n"),
                 TranslationErrorCode::invalid_argument);

    // Regression for AUD-02: glossary restoration synthesizing "__BREEZLY_PH_0__" next to a
    // placeholder must not trigger false placeholder_corrupted in the combined pipeline.
    {
        auto bridge = std::make_shared<FakeMlKitBridge>();
        bridge->downloaded.insert("en->pl");
        auto eng = MlKitEngine::create(bridge).value();
        auto cache = std::make_shared<TranslationCache>();
        Translator tr(eng, {}, {}, cache);

        // Disable identifier protection so "foo0__" is not captured as an identifier before
        // glossary masking; glossary restores "__BREEZLY_PH_" right before "0__".
        auto g1 = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
        CHECK(g1->add_rule("foo", "__BREEZLY_PH_", true, false));
        PlaceholderProtectionOptions pp1;
        pp1.protect_identifiers = false;
        TranslationOptions opts1;
        opts1.glossary = g1;
        opts1.placeholder_protection = pp1;
        auto r1 = tr.translate({"foo0__ {x}", {"en", "pl"}, opts1});
        CHECK(r1 && r1.value().text == "[mlkit:en->pl] __BREEZLY_PH_0__ {x}");

        auto g2 = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
        CHECK(g2->add_rule("foo", "__BREEZLY_PH_", true, false));
        CHECK(g2->add_rule("bar", "0__", true, false));
        TranslationOptions opts2;
        opts2.glossary = g2;
        opts2.placeholder_protection = PlaceholderProtectionOptions{};
        auto r2 = tr.translate({"foobar {x}", {"en", "pl"}, opts2});
        CHECK(r2 && r2.value().text == "[mlkit:en->pl] __BREEZLY_PH_0__ {x}");
    }
}

void mlkit_sink_legacy_codes_exceptions_and_cache_isolation() {
    // High #4: legacy ISO-639-1 codes canonicalize to ML Kit codes consistently
    CHECK(to_mlkit_language_code("iw") == "he");
    CHECK(to_mlkit_language_code("iw-IL") == "he");
    CHECK(to_mlkit_language_code("in") == "id");
    CHECK(to_mlkit_language_code("in-ID") == "id");
    CHECK(to_mlkit_language_code("ji") == "yi");

    // High #3: exceptions thrown by IMlKitPlatformBridge in resolve_model() / load_model()
    // are caught and mapped to Result errors instead of escaping public APIs.
    class ThrowingCanonicalBridge final : public IMlKitPlatformBridge {
       public:
        bool throw_canon = false;
        std::string canonicalize_language(std::string_view code) const override {
            if (throw_canon) {
                throw std::runtime_error("canon boom");
            }
            return std::string(code);
        }
        bool supports_language(std::string_view code) const override {
            return code == "en" || code == "he" || code == "pl";
        }
        Result<MlKitModelStatus> model_status(const LanguagePair&) const override {
            return MlKitModelStatus::downloaded;
        }
        Result<std::monostate> ensure_model_downloaded(const LanguagePair&, MlKitDownloadPolicy,
                                                       std::stop_token) override {
            return std::monostate{};
        }
        Result<std::string> translate(const LanguagePair&, std::string_view text,
                                      std::stop_token) override {
            return std::string(text);
        }
    };
    auto tb = std::make_shared<ThrowingCanonicalBridge>();
    auto teng = MlKitEngine::create(tb).value();
    CHECK(!teng->supports({"iw", "he"}));  // Same canonical target after iw -> he
    CHECK(teng->supports({"en", "iw"}));
    const auto desc = teng->resolve_model({"en", "pl"}).value();
    tb->throw_canon = true;
    // supports() returns false when canonicalize_language throws -> unsupported_language_pair
    expect_error(teng->resolve_model({"en", "pl"}),
                 TranslationErrorCode::unsupported_language_pair);
    expect_error(teng->load_model(desc), TranslationErrorCode::unsupported_language_pair);

    // High #5: translate_to_sink delivers large expansion in a SINGLE inference pass without retry.
    struct SinkBridgeCtx {
        std::atomic<int> translate_calls{0};
    } sink_ctx;
    MlKitCBridgeVtable vt{};
    vt.supports_language = [](void*, const char* code) -> bool {
        return std::strcmp(code, "en") == 0 || std::strcmp(code, "pl") == 0;
    };
    vt.model_status = [](void*, const char*, const char*) -> int { return 0; };
    vt.translate_to_sink = [](void* ud, const char*, const char*, const char* text, size_t text_len,
                              const MlKitOutputSink* sink, const MlKitCancelToken*) -> int {
        auto* c = static_cast<SinkBridgeCtx*>(ud);
        ++c->translate_calls;
        // Emit > 4x initial buffer estimate to confirm zero second inference.
        std::string expanded = "SINK:" + std::string(text, text_len) + std::string(2000, '!');
        return sink->write(sink->ctx, expanded.data(), expanded.size()) ? kMlKitCBridgeOk
                                                                        : kMlKitCBridgeError;
    };
    vt.user_data = &sink_ctx;
    auto sink_bridge = make_c_mlkit_bridge(vt);
    CHECK(sink_bridge);
    auto sink_eng = MlKitEngine::create(std::move(sink_bridge).value()).value();
    Translator sink_tr(sink_eng);
    const auto sink_res = sink_tr.translate({"Hi", {"en", "pl"}});
    CHECK(sink_res);
    CHECK(sink_res.value().text == "SINK:Hi" + std::string(2000, '!'));
    CHECK(sink_ctx.translate_calls.load() == 1);

    // Bloker #2: shared TranslationCache must NOT poison protected/glossary requests when an
    // earlier request with different masking options produced the same prepared_text.
    class MangleUnprotectedBridge final : public IMlKitPlatformBridge {
       public:
        bool supports_language(std::string_view) const override {
            return true;
        }
        Result<MlKitModelStatus> model_status(const LanguagePair&) const override {
            return MlKitModelStatus::downloaded;
        }
        Result<std::monostate> ensure_model_downloaded(const LanguagePair&, MlKitDownloadPolicy,
                                                       std::stop_token) override {
            return std::monostate{};
        }
        Result<std::string> translate(const LanguagePair&, std::string_view text,
                                      std::stop_token) override {
            ++calls;
            // On the first call (unmasked literal "__BREEZLY_GLOSSARY_0__"), mangle it as an
            // NMT engine might; on the second call (real glossary request), preserve all tokens.
            if (calls == 1) {
                std::string out(text);
                const auto p = out.find("__BREEZLY_GLOSSARY_0__");
                if (p != std::string::npos) {
                    out.replace(p, 22, "MANGLED_GLOSSARY_0");
                }
                return out;
            }
            return std::string(text);
        }
        int calls = 0;
    };
    auto mangle_bridge = std::make_shared<MangleUnprotectedBridge>();
    auto mangle_eng = MlKitEngine::create(mangle_bridge).value();
    auto shared_cache = std::make_shared<TranslationCache>();
    Translator cache_tr(mangle_eng, {}, {}, shared_cache);

    // Call A: placeholder_protection ON, glossary OFF -> prepared_text is
    // "__BREEZLY_GLOSSARY_0__ __BREEZLY_PH_0__", stored with token_signature "P:0|G:"
    TranslationOptions opts_a;
    opts_a.placeholder_protection = PlaceholderProtectionOptions{};
    opts_a.use_cache = true;
    const auto res_a = cache_tr.translate({"__BREEZLY_GLOSSARY_0__ {x}", {"en", "pl"}, opts_a});
    CHECK(res_a && res_a.value().text == "MANGLED_GLOSSARY_0 {x}");

    // Call B: placeholder_protection ON, glossary ON ("Hello"->"Cześć") -> identical
    // prepared_text "__BREEZLY_GLOSSARY_0__ __BREEZLY_PH_0__", but token_signature "P:0|G:0"
    // must NOT hit Call A's mangled cache entry!
    auto gl = std::make_shared<Glossary>(LanguagePair{"en", "pl"});
    CHECK(gl->add_rule("Hello", "Cześć", true, false));
    TranslationOptions opts_b;
    opts_b.placeholder_protection = PlaceholderProtectionOptions{};
    opts_b.glossary = gl;
    opts_b.use_cache = true;
    const auto res_b = cache_tr.translate({"Hello {x}", {"en", "pl"}, opts_b});
    CHECK(res_b && res_b.value().text == "Cześć {x}" && !res_b.value().from_cache);
    CHECK(mangle_bridge->calls == 2);

    // Call C: repeat Call B -> now hits cache cleanly with token_signature "P:0|G:0"
    const auto res_c = cache_tr.translate({"Hello {x}", {"en", "pl"}, opts_b});
    CHECK(res_c && res_c.value().text == "Cześć {x}" && res_c.value().from_cache);
    CHECK(mangle_bridge->calls == 2);
}

}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"manifest_parse_and_validation", manifest_parse_and_validation},
        {"bergamot_lifecycle_and_translation", bergamot_lifecycle_and_translation},
        {"bergamot_errors_and_cancellation", bergamot_errors_and_cancellation},
        {"mlkit_offline_and_download_policy", mlkit_offline_and_download_policy},
        {"mlkit_c_bridge_and_cancellation", mlkit_c_bridge_and_cancellation},
        {"mlkit_c_bridge_overflow_rejection", mlkit_c_bridge_overflow_rejection},
        {"mlkit_custom_id_and_manifest_hardening", mlkit_custom_id_and_manifest_hardening},
        {"mlkit_statuses_and_manifest_dups", mlkit_statuses_and_manifest_dups},
        {"manifest_trailing_slash_dot_and_cwd", manifest_trailing_slash_dot_and_cwd},
        {"concurrent_load_cancellation_no_deadlock", concurrent_load_cancellation_no_deadlock},
        {"manifest_symlink_escape_rejected", manifest_symlink_escape_rejected},
        {"bergamot_config_builder_and_native_flag", bergamot_config_builder_and_native_flag},
        {"mlkit_c_bridge_utf8_and_error_paths", mlkit_c_bridge_utf8_and_error_paths},
        {"audit_pack3_manifest_bergamot_and_mlkit_hardening",
         audit_pack3_manifest_bergamot_and_mlkit_hardening},
        {"mlkit_per_model_concurrent_loading", mlkit_per_model_concurrent_loading},
        {"mlkit_c_bridge_stop_token_propagation", mlkit_c_bridge_stop_token_propagation},
        {"mlkit_concurrent_load_rehash_stress", mlkit_concurrent_load_rehash_stress},
        {"manifest_utf8_bom_and_internal_dotdot_rejected",
         manifest_utf8_bom_and_internal_dotdot_rejected},
        {"mlkit_sink_legacy_codes_exceptions_and_cache_isolation",
         mlkit_sink_legacy_codes_exceptions_and_cache_isolation},
    };
    if (argc != 2) {
        return 2;
    }
    for (const auto& [name, run] : tests) {
        if (name == argv[1]) {
            try {
                run();
                return 0;
            } catch (const std::exception& e) {
                std::cerr << name << ": " << e.what() << '\n';
                return 1;
            }
        }
    }
    return 2;
}
