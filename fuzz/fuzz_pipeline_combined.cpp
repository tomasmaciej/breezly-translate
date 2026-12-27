#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "breezly/text/utf8.hpp"
#include "breezly/translator.hpp"

namespace {

void check(bool condition) {
    if (!condition) {
        std::abort();
    }
}

std::string_view consume_nul_field(std::string_view& remaining) {
    const std::size_t nul = remaining.find('\0');
    if (nul == std::string_view::npos) {
        std::string_view field = remaining;
        remaining = {};
        return field;
    }
    std::string_view field = remaining.substr(0, nul);
    remaining.remove_prefix(nul + 1);
    return field;
}

class EchoModel final : public breezly::ITranslationModel {
   public:
    breezly::Result<breezly::EngineTranslationResult> translate(
        const breezly::EngineTranslationRequest& request, std::stop_token) override {
        return breezly::EngineTranslationResult{std::string(request.text)};
    }
};

class EchoEngine final : public breezly::ITranslationEngine {
   public:
    breezly::EngineDescriptor descriptor() const override {
        return {"fuzz_echo"};
    }
    bool supports(const breezly::LanguagePair& pair) const override {
        return pair.source == "en" && pair.target == "pl";
    }
    breezly::Result<breezly::ModelDescriptor> resolve_model(
        const breezly::LanguagePair& pair) const override {
        breezly::ModelDescriptor desc;
        desc.model_id = "echo-en-pl";
        desc.engine_id = "fuzz_echo";
        desc.version = "1";
        desc.supported_pairs = {pair};
        desc.max_concurrency = 1;
        return desc;
    }
    breezly::Result<std::unique_ptr<breezly::ITranslationModel>> load_model(
        const breezly::ModelDescriptor&, std::stop_token) override {
        return std::unique_ptr<breezly::ITranslationModel>(std::make_unique<EchoModel>());
    }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 2) {
        return 0;
    }

    const std::uint8_t ph_flags = data[0];
    const std::uint8_t gl_header = data[1];
    const std::size_t rule_count = gl_header & 0x07U;
    const std::size_t custom_lit_count = (gl_header >> 3) & 0x03U;
    const bool use_cache = (gl_header & 0x20U) != 0;

    std::string_view remaining(reinterpret_cast<const char*>(data + 2), size - 2);

    breezly::PlaceholderProtectionOptions pp_opts;
    pp_opts.protect_braced_variables = (ph_flags & 0x01U) != 0;
    pp_opts.protect_identifiers = (ph_flags & 0x02U) != 0;
    pp_opts.protect_urls = (ph_flags & 0x04U) != 0;
    pp_opts.protect_html_tags = (ph_flags & 0x08U) != 0;
    pp_opts.protect_inline_code = (ph_flags & 0x10U) != 0;
    pp_opts.protect_printf_tokens = (ph_flags & 0x20U) != 0;
    for (std::size_t i = 0; i < custom_lit_count && !remaining.empty(); ++i) {
        pp_opts.custom_literals.emplace_back(consume_nul_field(remaining));
    }

    auto glossary = std::make_shared<breezly::Glossary>(breezly::LanguagePair{"en", "pl"});
    auto identity_glossary = std::make_shared<breezly::Glossary>(breezly::LanguagePair{"en", "pl"});
    for (std::size_t i = 0; i < rule_count && !remaining.empty(); ++i) {
        const auto rule_flags = static_cast<unsigned char>(remaining[0]);
        remaining.remove_prefix(1);
        const std::string_view src = consume_nul_field(remaining);
        const std::string_view dst = consume_nul_field(remaining);
        const bool cs = (rule_flags & 0x01U) != 0;
        const bool ww = (rule_flags & 0x02U) != 0;
        (void)glossary->add_rule(src, dst, cs, ww);
        if (cs) {
            (void)identity_glossary->add_rule(src, src, true, ww);
        }
    }

    const std::string_view text = remaining;
    if (!breezly::is_valid_utf8(text)) {
        return 0;
    }

    static const auto kEngine = std::make_shared<EchoEngine>();
    auto cache = use_cache ? std::make_shared<breezly::TranslationCache>() : nullptr;
    breezly::Translator translator(kEngine, {}, {}, cache);

    breezly::TranslationOptions opts;
    opts.placeholder_protection = pp_opts;
    opts.glossary = glossary;
    opts.use_cache = use_cache;

    auto res = translator.translate({std::string(text), {"en", "pl"}, opts});
    if (!res) {
        // Under an echo engine, valid inputs with valid options must never fail with
        // placeholder_corrupted (AUD-02 cross-stage synthesis regression invariant).
        check(res.error().code != breezly::TranslationErrorCode::placeholder_corrupted);
        return 0;
    }
    check(breezly::is_valid_utf8(res.value().text));

    if (use_cache && !text.empty()) {
        auto res2 = translator.translate({std::string(text), {"en", "pl"}, opts});
        check(res2.has_value());
        check(res2.value().text == res.value().text);

        // Verify shared cache never causes placeholder_corrupted when a second call translates the
        // same text with a different protection/glossary configuration.
        breezly::TranslationOptions plain_opts;
        plain_opts.use_cache = true;
        auto plain_res = translator.translate({std::string(text), {"en", "pl"}, plain_opts});
        if (!plain_res) {
            check(plain_res.error().code != breezly::TranslationErrorCode::placeholder_corrupted);
        }
    }

    // With identity glossary rules + echo engine, the full combined pipeline must round-trip 1:1.
    if (!identity_glossary->empty()) {
        breezly::TranslationOptions id_opts;
        id_opts.placeholder_protection = pp_opts;
        id_opts.glossary = identity_glossary;
        id_opts.use_cache = false;
        auto id_res = translator.translate({std::string(text), {"en", "pl"}, id_opts});
        if (!id_res) {
            // Only input_too_large is possible when CS-only rules expand more tokens than a
            // longer CI rule in `glossary`; placeholder_corrupted must never happen.
            check(id_res.error().code == breezly::TranslationErrorCode::input_too_large);
        } else {
            check(id_res.value().text == text);
        }
    }

    return 0;
}
