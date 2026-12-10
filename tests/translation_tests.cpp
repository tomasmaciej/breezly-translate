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
#include "support/mock_backend.hpp"

using namespace breezly_translate;
using breezly_translate::test::MockBackend;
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
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto& req, auto) -> Result<BackendTranslationResult> {
        CHECK(req.text == "Hello");
        return BackendTranslationResult{"Cześć"};
    };
    Translator translator(backend);
    const auto result = translator.translate(request);
    CHECK(result);
    CHECK(result.value().text == "Cześć");
    CHECK(result.value().backend_id == "mock");
    CHECK(result.value().model_id == "en-pl");
    CHECK(result.value().model_version == "1");
    CHECK(result.value().languages == request.languages);
}
void validation() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    expect_error(translator.translate({"hello", {"", "pl"}}),
                 TranslationErrorCode::invalid_argument);
    expect_error(translator.translate({"hello", {"en_US", "pl"}}),
                 TranslationErrorCode::invalid_argument);
    CHECK(backend->state->loads == 0);
    expect_error(Translator(nullptr).translate(request), TranslationErrorCode::backend_unavailable);
}
void utf8() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    for (const auto* invalid :
         {"\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xE2\x82", "\x80", "\xE0\x80\x80"}) {
        expect_error(translator.translate({invalid, {"en", "pl"}}),
                     TranslationErrorCode::invalid_utf8);
    }
    CHECK(backend->state->loads == 0);
    const auto r = translator.translate({"Zażółć gęślą jaźń 🌍 中文", {"pl", "en"}});
    CHECK(r && r.value().text == "Zażółć gęślą jaźń 🌍 中文");
}
void language() {
    CHECK(normalize_language_tag("ZH-hANT-tw").value() == "zh-Hant-TW");
    CHECK(normalize_language_tag("es-419").value() == "es-419");
    CHECK(!normalize_language_tag("en-"));
    CHECK(!normalize_language_tag("en-US-extra"));
    CHECK(!normalize_language_tag("en-x-private"));
    Translator translator(std::make_shared<MockBackend>());
    auto r = translator.translate({"Hello", {"EN", "PL"}});
    CHECK(r && r.value().languages == request.languages);
}
void limits() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend, {.max_input_bytes = 4});
    expect_error(translator.translate(request), TranslationErrorCode::input_too_large);
    backend->max_input_bytes = 4;
    expect_error(Translator(backend).translate(request), TranslationErrorCode::input_too_large);
    CHECK(backend->state->loads == 0);
}
void unsupported() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    expect_error(translator.translate({"Hello", {"en", "ja"}}),
                 TranslationErrorCode::unsupported_language_pair);
    CHECK(backend->state->loads == 0);
}
void backend_errors() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    backend->missing_model = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_not_found);
    backend->missing_model = false;
    backend->bad_descriptor = true;
    expect_error(translator.translate(request), TranslationErrorCode::internal_error);
    backend->bad_descriptor = false;
    backend->null_model = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_load_failed);
}
void cancellation() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    std::stop_source stop;
    stop.request_stop();
    expect_error(translator.translate(request, stop.get_token()), TranslationErrorCode::cancelled);
    CHECK(backend->state->loads == 0);
    std::stop_source during;
    backend->state->on_translate = [&](const auto&,
                                       auto token) -> Result<BackendTranslationResult> {
        during.request_stop();
        CHECK(token.stop_requested());
        return BackendTranslationResult{"late output"};
    };
    expect_error(translator.translate(request, during.get_token()),
                 TranslationErrorCode::cancelled);
}
void reuse() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    CHECK(translator.translate(request));
    CHECK(translator.translate(request));
    CHECK(backend->state->loads == 1);
    CHECK(backend->state->calls == 2);
}
void switch_model() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    CHECK(translator.translate(request));
    CHECK(translator.translate({"Cześć", {"pl", "en"}}));
    CHECK(backend->state->loads == 2);
    CHECK(backend->state->destroyed == 1);
    CHECK(translator.translate(request));
    CHECK(backend->state->loads == 3);
    CHECK(backend->state->destroyed == 2);
}
void lease_lifetime() {
    auto backend = std::make_shared<MockBackend>();
    auto state = backend->state;
    auto provider = std::make_unique<StandaloneModelProvider>();
    auto desc = backend->resolve_model(request.languages);
    auto lease = provider->acquire(backend, desc.value());
    CHECK(lease && lease.value());
    provider.reset();
    backend.reset();
    CHECK(state->destroyed == 0);
    CHECK(lease.value().model().translate({request.text, request.languages}));
    lease.value() = ModelLease{};
    CHECK(state->destroyed == 1);
}
void lease_move() {
    static_assert(!std::is_copy_constructible_v<ModelLease>);
    static_assert(std::is_nothrow_move_constructible_v<ModelLease>);
    auto backend = std::make_shared<MockBackend>();
    StandaloneModelProvider provider;
    auto desc = backend->resolve_model(request.languages);
    auto result = provider.acquire(backend, desc.value());
    CHECK(result);
    auto lease = std::move(result).value();
    CHECK(lease && !result.value());
    std::thread release([l = std::move(lease)]() mutable { l = ModelLease{}; });
    release.join();
    CHECK(!lease);
    CHECK(provider.acquire(backend, desc.value()));
}
void concurrency() {
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto& req, auto) -> Result<BackendTranslationResult> {
        std::this_thread::sleep_for(2ms);
        return BackendTranslationResult{std::string(req.text)};
    };
    Translator translator(backend);
    std::vector<std::future<Result<TranslationResult>>> tasks;
    for (int i = 0; i < 16; ++i) {
        tasks.push_back(
            std::async(std::launch::async, [&] { return translator.translate(request); }));
    }
    for (auto& task : tasks) {
        CHECK(task.get());
    }
    CHECK(backend->state->loads == 1);
    CHECK(backend->state->calls == 16);
    CHECK(backend->state->peak == 1);
}
void waiting_cancel() {
    auto backend = std::make_shared<MockBackend>();
    StandaloneModelProvider provider;
    auto desc = backend->resolve_model(request.languages);
    auto held = provider.acquire(backend, desc.value());
    CHECK(held);
    std::stop_source stop;
    std::promise<void> started;
    auto ready = started.get_future();
    auto task = std::async(std::launch::async, [&] {
        started.set_value();
        return provider.acquire(backend, desc.value(), stop.get_token());
    });
    ready.get();
    CHECK(task.wait_for(20ms) == std::future_status::timeout);
    stop.request_stop();
    expect_error(task.get(), TranslationErrorCode::cancelled);
    held.value() = ModelLease{};
    CHECK(provider.acquire(backend, desc.value()));
}
void retry_failure() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    backend->state->fail_load = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_load_failed);
    backend->state->fail_load = false;
    CHECK(translator.translate(request));
    CHECK(backend->state->loads == 2);
}
void output_validation() {
    auto backend = std::make_shared<MockBackend>();
    backend->state->on_translate = [](const auto&, auto) -> Result<BackendTranslationResult> {
        return BackendTranslationResult{"\xFF"};
    };
    Translator translator(backend);
    expect_error(translator.translate(request), TranslationErrorCode::translation_failed);
    backend->state->on_translate = [](const auto&, auto) -> Result<BackendTranslationResult> {
        return BackendTranslationResult{"too long"};
    };
    expect_error(Translator(backend, {.max_output_bytes = 3}).translate(request),
                 TranslationErrorCode::translation_failed);
}
class RejectingProvider final : public IModelProvider {
   public:
    int calls = 0;
    Result<ModelLease> acquire(const std::shared_ptr<ITranslationBackend>&, const ModelDescriptor&,
                               std::stop_token) override {
        ++calls;
        return TranslationError{TranslationErrorCode::insufficient_memory, "Budget denied", "mock"};
    }
};
void provider_injection() {
    auto backend = std::make_shared<MockBackend>();
    auto provider = std::make_shared<RejectingProvider>();
    Translator translator(backend, {}, provider);
    expect_error(translator.translate(request), TranslationErrorCode::insufficient_memory);
    CHECK(provider->calls == 1);
    CHECK(backend->state->loads == 0);
}
void identity() {
    Translator translator(nullptr);
    auto same = translator.translate({"Cześć", {"PL", "pl"}});
    CHECK(same && same.value().text == "Cześć" && same.value().backend_id.empty());
    auto empty = translator.translate({"", {"en", "pl"}});
    CHECK(empty && empty.value().text.empty());
}
void exception_release() {
    auto backend = std::make_shared<MockBackend>();
    Translator translator(backend);
    backend->state->throw_load = true;
    expect_error(translator.translate(request), TranslationErrorCode::model_load_failed);
    backend->state->throw_load = false;
    backend->state->on_translate = [](const auto&, auto) -> Result<BackendTranslationResult> {
        throw std::runtime_error("backend exception");
    };
    expect_error(translator.translate(request), TranslationErrorCode::internal_error);
    backend->state->on_translate = {};
    CHECK(translator.translate(request));
    CHECK(backend->state->loads == 2);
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
        {"backend_errors", backend_errors},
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
