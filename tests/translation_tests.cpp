#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "breezly_translate/resource/standalone_provider.hpp"
#include "breezly_translate/translator.hpp"
#include "support/mock_engine.hpp"

using namespace breezly_translate;
using breezly_translate::test::MockEngine;
using namespace std::chrono_literals;

#define CHECK(expr)                          \
    do {                                     \
        if (!(expr))                         \
            throw std::runtime_error(#expr); \
    } while (false)

namespace {
const TranslationRequest request{"Hello", {"en", "pl"}};

template <typename T>
void expect_error(const Result<T>& result, TranslationErrorCode code) {
    CHECK(!result);
    CHECK(result.error().code == code);
}

void basic() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        CHECK(req.text == "Hello");
        return EngineTranslationResult{"Cześć"};
    };
    Translator translator(engine);
    const auto result = translator.translate(request);
    CHECK(result);
    CHECK(result.value().text == "Cześć");
    CHECK(result.value().engine_id == "mock");
    CHECK(result.value().model_id == "en-pl");
    CHECK(result.value().model_version == "1");
    CHECK(result.value().languages == request.languages);
}
void validation() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    expect_error(translator.translate({"hello", {"", "pl"}}),
                 TranslationErrorCode::invalid_argument);
    expect_error(translator.translate({"hello", {"en_US", "pl"}}),
                 TranslationErrorCode::invalid_argument);
    CHECK(engine->state->loads == 0);
    expect_error(Translator(nullptr).translate(request), TranslationErrorCode::engine_unavailable);
}
void utf8() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    for (const auto* invalid :
         {"\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xE2\x82", "\x80", "\xE0\x80\x80"}) {
        expect_error(translator.translate({invalid, {"en", "pl"}}),
                     TranslationErrorCode::invalid_utf8);
    }
    CHECK(engine->state->loads == 0);
    const auto r = translator.translate({"Zażółć gęślą jaźń 🌍 中文", {"pl", "en"}});
    CHECK(r && r.value().text == "Zażółć gęślą jaźń 🌍 中文");
}
void language() {
    CHECK(normalize_language_tag("ZH-hANT-tw").value() == "zh-Hant-TW");
    CHECK(normalize_language_tag("es-419").value() == "es-419");
    CHECK(!normalize_language_tag("en-"));
    CHECK(!normalize_language_tag("en-US-extra"));
    CHECK(!normalize_language_tag("en-x-private"));
    Translator translator(std::make_shared<MockEngine>());
    auto r = translator.translate({"Hello", {"EN", "PL"}});
    CHECK(r && r.value().languages == request.languages);
}
void limits() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine, {.max_input_bytes = 4});
    expect_error(translator.translate(request), TranslationErrorCode::input_too_large);
    engine->max_input_bytes = 4;
    expect_error(Translator(engine).translate(request), TranslationErrorCode::input_too_large);
    CHECK(engine->state->loads == 0);
}
void unsupported() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    expect_error(translator.translate({"Hello", {"en", "ja"}}),
                 TranslationErrorCode::unsupported_language_pair);
    CHECK(engine->state->loads == 0);
}
void engine_errors() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    engine->missing_model = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_not_found);
    engine->missing_model = false;
    engine->bad_descriptor = true;
    expect_error(translator.translate(request), TranslationErrorCode::internal_error);
    engine->bad_descriptor = false;
    engine->null_model = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_load_failed);
}
void cancellation() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    std::stop_source stop;
    stop.request_stop();
    expect_error(translator.translate(request, stop.get_token()), TranslationErrorCode::cancelled);
    CHECK(engine->state->loads == 0);
    std::stop_source during;
    engine->state->on_translate = [&](const auto&, auto token) -> Result<EngineTranslationResult> {
        during.request_stop();
        CHECK(token.stop_requested());
        return EngineTranslationResult{"late output"};
    };
    expect_error(translator.translate(request, during.get_token()),
                 TranslationErrorCode::cancelled);
}
void reuse() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    CHECK(translator.translate(request));
    CHECK(translator.translate(request));
    CHECK(engine->state->loads == 1);
    CHECK(engine->state->calls == 2);
}
void switch_model() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    CHECK(translator.translate(request));
    CHECK(translator.translate({"Cześć", {"pl", "en"}}));
    CHECK(engine->state->loads == 2);
    CHECK(engine->state->destroyed == 1);
    CHECK(translator.translate(request));
    CHECK(engine->state->loads == 3);
    CHECK(engine->state->destroyed == 2);
}
void lease_lifetime() {
    auto engine = std::make_shared<MockEngine>();
    auto state = engine->state;
    auto provider = std::make_unique<StandaloneModelProvider>();
    auto desc = engine->resolve_model(request.languages);
    auto lease = provider->acquire(engine, desc.value());
    CHECK(lease && lease.value());
    provider.reset();
    engine.reset();
    CHECK(state->destroyed == 0);
    CHECK(lease.value().model().translate({request.text, request.languages}));
    lease.value() = ModelLease{};
    CHECK(state->destroyed == 1);
}
void lease_move() {
    static_assert(!std::is_copy_constructible_v<ModelLease>);
    static_assert(std::is_nothrow_move_constructible_v<ModelLease>);
    auto engine = std::make_shared<MockEngine>();
    StandaloneModelProvider provider;
    auto desc = engine->resolve_model(request.languages);
    auto result = provider.acquire(engine, desc.value());
    CHECK(result);
    auto lease = std::move(result).value();
    CHECK(lease && !result.value());
    std::thread release([l = std::move(lease)]() mutable { l = ModelLease{}; });
    release.join();
    CHECK(!lease);
    CHECK(provider.acquire(engine, desc.value()));
}
void concurrency() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto& req, auto) -> Result<EngineTranslationResult> {
        std::this_thread::sleep_for(2ms);
        return EngineTranslationResult{std::string(req.text)};
    };
    Translator translator(engine);
    std::vector<std::future<Result<TranslationResult>>> tasks;
    for (int i = 0; i < 16; ++i) {
        tasks.push_back(
            std::async(std::launch::async, [&] { return translator.translate(request); }));
    }
    for (auto& task : tasks) {
        CHECK(task.get());
    }
    CHECK(engine->state->loads == 1);
    CHECK(engine->state->calls == 16);
    CHECK(engine->state->peak == 1);
}
void waiting_cancel() {
    auto engine = std::make_shared<MockEngine>();
    StandaloneModelProvider provider;
    auto desc = engine->resolve_model(request.languages);
    auto held = provider.acquire(engine, desc.value());
    CHECK(held);
    std::stop_source stop;
    std::promise<void> started;
    auto ready = started.get_future();
    auto task = std::async(std::launch::async, [&] {
        started.set_value();
        return provider.acquire(engine, desc.value(), stop.get_token());
    });
    ready.get();
    CHECK(task.wait_for(20ms) == std::future_status::timeout);
    stop.request_stop();
    expect_error(task.get(), TranslationErrorCode::cancelled);
    held.value() = ModelLease{};
    CHECK(provider.acquire(engine, desc.value()));
}
void retry_failure() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    engine->state->fail_load = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_load_failed);
    engine->state->fail_load = false;
    CHECK(translator.translate(request));
    CHECK(engine->state->loads == 2);
}
void output_validation() {
    auto engine = std::make_shared<MockEngine>();
    engine->state->on_translate = [](const auto&, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{"\xFF"};
    };
    Translator translator(engine);
    expect_error(translator.translate(request), TranslationErrorCode::translation_failed);
    engine->state->on_translate = [](const auto&, auto) -> Result<EngineTranslationResult> {
        return EngineTranslationResult{"too long"};
    };
    expect_error(Translator(engine, {.max_output_bytes = 3}).translate(request),
                 TranslationErrorCode::translation_failed);
}
class RejectingProvider final : public IModelProvider {
   public:
    int calls = 0;
    Result<ModelLease> acquire(const std::shared_ptr<ITranslationEngine>&, const ModelDescriptor&,
                               std::stop_token) override {
        ++calls;
        return TranslationError{TranslationErrorCode::insufficient_memory, "Budget denied", "mock"};
    }
};
void provider_injection() {
    auto engine = std::make_shared<MockEngine>();
    auto provider = std::make_shared<RejectingProvider>();
    Translator translator(engine, {}, provider);
    expect_error(translator.translate(request), TranslationErrorCode::insufficient_memory);
    CHECK(provider->calls == 1);
    CHECK(engine->state->loads == 0);
}
void identity() {
    Translator translator(nullptr);
    auto same = translator.translate({"Cześć", {"PL", "pl"}});
    CHECK(same && same.value().text == "Cześć" && same.value().engine_id.empty());
    auto empty = translator.translate({"", {"en", "pl"}});
    CHECK(empty && empty.value().text.empty());
}
void exception_release() {
    auto engine = std::make_shared<MockEngine>();
    Translator translator(engine);
    engine->state->throw_load = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_load_failed);
    engine->state->throw_load = false;
    engine->state->on_translate = [](const auto&, auto) -> Result<EngineTranslationResult> {
        throw std::runtime_error("engine exception");
    };
    expect_error(translator.translate(request), TranslationErrorCode::internal_error);
    engine->state->on_translate = {};
    CHECK(translator.translate(request));
    CHECK(engine->state->loads == 2);
}
}  // namespace

int main(int argc, char** argv) {
    const std::pair<std::string_view, void (*)()> tests[] = {
        {"basic", basic},
        {"validation", validation},
        {"utf8", utf8},
        {"language", language},
        {"limits", limits},
        {"unsupported", unsupported},
        {"engine_errors", engine_errors},
        {"cancellation", cancellation},
        {"reuse", reuse},
        {"switch_model", switch_model},
        {"lease_lifetime", lease_lifetime},
        {"lease_move", lease_move},
        {"concurrency", concurrency},
        {"waiting_cancel", waiting_cancel},
        {"retry_failure", retry_failure},
        {"output_validation", output_validation},
        {"provider_injection", provider_injection},
        {"identity", identity},
        {"exception_release", exception_release},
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
