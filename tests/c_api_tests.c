#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "breezly.h"

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #expr); \
            exit(1);                                                           \
        }                                                                      \
    } while (0)

typedef struct mock_ctx {
    int calls;
    int destroyed;
    bool drop_output;
    bool fail_engine;
    const char* prefix;
} mock_ctx_t;

static bool mock_supports(void* user_data, const char* src, const char* dst) {
    (void)user_data;
    return (strcmp(src, "en") == 0 && strcmp(dst, "pl") == 0) ||
           (strcmp(src, "pl") == 0 && strcmp(dst, "en") == 0);
}

static bt_status_t mock_translate(void* user_data, const char* text, size_t text_len,
                                  const char* src, const char* dst, char* out_buf, size_t out_cap,
                                  size_t* out_written) {
    mock_ctx_t* ctx = (mock_ctx_t*)user_data;
    (void)src;
    (void)dst;
    ctx->calls++;
    if (ctx->fail_engine) {
        return BT_ERR_TRANSLATION_FAILED;
    }
    if (ctx->drop_output) {
        const char* dropped = "dropped";
        size_t len = strlen(dropped);
        *out_written = len;
        if (!out_buf || out_cap <= len) {
            return BT_ERR_INSUFFICIENT_MEMORY;
        }
        memcpy(out_buf, dropped, len + 1);
        return BT_OK;
    }
    const char* prefix = ctx->prefix ? ctx->prefix : "";
    size_t prefix_len = strlen(prefix);
    size_t total = prefix_len + text_len;
    *out_written = total;
    if (!out_buf || out_cap <= total) {
        return BT_ERR_INSUFFICIENT_MEMORY;
    }
    if (prefix_len > 0) {
        memcpy(out_buf, prefix, prefix_len);
    }
    if (text_len > 0) {
        memcpy(out_buf + prefix_len, text, text_len);
    }
    out_buf[total] = '\0';
    return BT_OK;
}

static void mock_destroy(void* user_data) {
    mock_ctx_t* ctx = (mock_ctx_t*)user_data;
    if (ctx) {
        ctx->destroyed++;
    }
}

static bt_engine_t* make_mock_engine(mock_ctx_t* ctx) {
    bt_engine_vtable_t vtable;
    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = sizeof(vtable);
    vtable.engine_id = "c-mock";
    vtable.model_version = "2";
    vtable.supports = mock_supports;
    vtable.translate = mock_translate;
    vtable.destroy_user_data = mock_destroy;
    vtable.user_data = ctx;

    bt_engine_t* engine = NULL;
    bt_error_t err = {0};
    CHECK(bt_engine_create(&vtable, &engine, &err) == BT_OK);
    CHECK(engine != NULL);
    bt_error_clear(&err);
    return engine;
}

static void test_basic_and_version(void) {
    CHECK(strcmp(bt_version_string(), "0.1.0") == 0);

    mock_ctx_t ctx = {0};
    ctx.prefix = "PL:";
    bt_engine_t* engine = make_mock_engine(&ctx);

    bt_translator_t* translator = NULL;
    bt_error_t err = {0};
    CHECK(bt_translator_create(engine, NULL, NULL, &translator, &err) == BT_OK);
    /* Engine handle can be destroyed safely while translator still holds shared ownership. */
    bt_engine_destroy(engine);
    CHECK(ctx.destroyed == 0);

    bt_translation_result_t res = {0};
    CHECK(bt_translator_translate(translator, "Hello", 5, "EN", "PL", NULL, NULL, &res, &err) ==
          BT_OK);
    CHECK(res.text_len == 8 && strcmp(res.text, "PL:Hello") == 0);
    CHECK(strcmp(res.source_language, "en") == 0);
    CHECK(strcmp(res.target_language, "pl") == 0);
    CHECK(strcmp(res.engine_id, "c-mock") == 0);
    CHECK(strcmp(res.model_id, "en-pl") == 0);
    CHECK(strcmp(res.model_version, "2") == 0);
    CHECK(!res.from_cache);
    bt_translation_result_free(&res);

    bt_language_detection_result_t det = {0};
    const char* pl_sample = "Dzień dobry, dziękuję bardzo za pomoc!";
    CHECK(bt_detect_language(pl_sample, strlen(pl_sample), &det, &err) == BT_OK);
    CHECK(strcmp(det.language, "pl") == 0 && det.is_reliable && det.confidence >= 0.5f);
    bt_language_detection_result_free(&det);

    bt_translator_destroy(translator);
    CHECK(ctx.destroyed == 1);
    bt_error_clear(&err);
}

static void test_validation_and_errors(void) {
    mock_ctx_t ctx = {0};
    bt_engine_t* engine = make_mock_engine(&ctx);
    bt_translator_t* translator = NULL;
    bt_error_t err = {0};
    CHECK(bt_translator_create(engine, NULL, NULL, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    bt_translation_result_t res = {0};
    CHECK(bt_translator_translate(NULL, "Hi", 2, "en", "pl", NULL, NULL, &res, &err) ==
          BT_ERR_INVALID_ARGUMENT);
    CHECK(err.status == BT_ERR_INVALID_ARGUMENT && err.message != NULL);
    bt_error_clear(&err);

    CHECK(bt_translator_translate(translator, "\xC0\xAF", 2, "en", "pl", NULL, NULL, &res, &err) ==
          BT_ERR_INVALID_UTF8);
    bt_error_clear(&err);
    CHECK(bt_translator_translate(translator, "Hi", 2, "en", "ja", NULL, NULL, &res, &err) ==
          BT_ERR_UNSUPPORTED_LANGUAGE_PAIR);
    bt_error_clear(&err);

    ctx.fail_engine = true;
    CHECK(bt_translator_translate(translator, "Hi", 2, "en", "pl", NULL, NULL, &res, &err) ==
          BT_ERR_TRANSLATION_FAILED);
    CHECK(strcmp(err.engine_id, "c-mock") == 0);

    bt_error_clear(&err);
    bt_translator_destroy(translator);
}

static void test_glossary_and_placeholders(void) {
    mock_ctx_t ctx = {0};
    bt_engine_t* engine = make_mock_engine(&ctx);
    bt_translator_t* translator = NULL;
    bt_error_t err = {0};
    CHECK(bt_translator_create(engine, NULL, NULL, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    bt_glossary_t* glossary = NULL;
    CHECK(bt_glossary_create("EN", "PL", &glossary, &err) == BT_OK);
    CHECK(bt_glossary_add_rule(glossary, "Mana Potion", "Mikstura Many", true, &err) == BT_OK);
    CHECK(bt_glossary_size(glossary) == 1);

    bt_translation_options_t opts = bt_translation_options_default();
    opts.glossary = glossary;
    opts.placeholder_protection.enabled = true;

    const char* input = "Give Mana Potion to {player_name} at NPC_001.";
    bt_translation_result_t res = {0};
    CHECK(bt_translator_translate(translator, input, strlen(input), "en", "pl", &opts, NULL, &res,
                                  &err) == BT_OK);
    CHECK(strcmp(res.text, "Give Mikstura Many to {player_name} at NPC_001.") == 0);
    bt_translation_result_free(&res);

    /* Engine corrupts placeholder -> BT_ERR_PLACEHOLDER_CORRUPTED */
    ctx.drop_output = true;
    CHECK(bt_translator_translate(translator, input, strlen(input), "en", "pl", &opts, NULL, &res,
                                  &err) == BT_ERR_PLACEHOLDER_CORRUPTED);
    CHECK(strcmp(err.engine_id, "c-mock") == 0);

    bt_error_clear(&err);
    bt_glossary_destroy(glossary);
    bt_translator_destroy(translator);
}

static void test_cache_and_session(void) {
    mock_ctx_t ctx = {0};
    ctx.prefix = "TR:";
    bt_engine_t* engine = make_mock_engine(&ctx);

    bt_cache_config_t cache_cfg = bt_cache_config_default();
    cache_cfg.max_entries = 16;
    bt_cache_t* cache = NULL;
    bt_error_t err = {0};
    CHECK(bt_cache_create(&cache_cfg, &cache, &err) == BT_OK);

    bt_translator_t* translator = NULL;
    CHECK(bt_translator_create(engine, NULL, cache, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    bt_translation_options_t opts = bt_translation_options_default();
    opts.placeholder_protection.enabled = true;

    bt_session_t* session = NULL;
    CHECK(bt_session_create(translator, "en", "pl", &opts, &session, &err) == BT_OK);

    bt_translation_result_t r1 = {0};
    CHECK(bt_session_translate(session, "{alice}", 7, NULL, &r1, &err) == BT_OK);
    CHECK(strcmp(r1.text, "TR:{alice}") == 0 && !r1.from_cache);
    bt_translation_result_free(&r1);

    bt_translation_result_t r2 = {0};
    CHECK(bt_session_translate(session, "{bob}", 5, NULL, &r2, &err) == BT_OK);
    CHECK(strcmp(r2.text, "TR:{bob}") == 0 && r2.from_cache);
    bt_translation_result_free(&r2);

    bt_cache_stats_t stats = bt_cache_stats(cache);
    CHECK(stats.hits == 1 && stats.misses == 1 && stats.entries == 1);
    CHECK(ctx.calls == 1);

    bt_cache_clear(cache);
    CHECK(bt_cache_stats(cache).entries == 0);

    bt_error_clear(&err);
    bt_session_destroy(session);
    bt_translator_destroy(translator);
    bt_cache_destroy(cache);
}

static void test_streaming_and_cancellation(void) {
    mock_ctx_t ctx = {0};
    bt_engine_t* engine = make_mock_engine(&ctx);
    bt_translator_t* translator = NULL;
    bt_error_t err = {0};
    CHECK(bt_translator_create(engine, NULL, NULL, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    bt_stream_t* stream = NULL;
    CHECK(bt_stream_create(translator, "pl", "en", NULL, &stream, &err) == BT_OK);
    CHECK(bt_stream_state(stream) == BT_STREAM_ACTIVE);

    /* Push valid multi-byte UTF-8 split across chunks */
    const char* full = "Cześć. Druga";
    bt_translation_result_list_t list = {0};
    CHECK(bt_stream_push(stream, full, 5, NULL, &list, &err) == BT_OK);
    CHECK(list.count == 0);
    bt_translation_result_list_free(&list);

    CHECK(bt_stream_push(stream, full + 5, strlen(full) - 5, NULL, &list, &err) == BT_OK);
    CHECK(list.count == 1);
    CHECK(strcmp(list.items[0].text, "Cześć.") == 0);
    bt_translation_result_list_free(&list);

    CHECK(bt_stream_finish(stream, NULL, &list, &err) == BT_OK);
    CHECK(list.count == 1);
    CHECK(strcmp(list.items[0].text, "Druga") == 0);
    bt_translation_result_list_free(&list);
    CHECK(bt_stream_state(stream) == BT_STREAM_FINISHED);

    CHECK(bt_stream_push(stream, "late", 4, NULL, &list, &err) == BT_ERR_INVALID_STREAM_STATE);
    bt_error_clear(&err);
    bt_stream_destroy(stream);

    /* Cancellation via bt_cancel_token_t */
    bt_cancel_token_t* token = bt_cancel_token_create();
    CHECK(token != NULL && !bt_cancel_token_is_cancelled(token));
    bt_cancel_token_cancel(token);
    CHECK(bt_cancel_token_is_cancelled(token));

    bt_stream_t* cancelled_stream = NULL;
    CHECK(bt_stream_create(translator, "en", "pl", NULL, &cancelled_stream, &err) == BT_OK);
    CHECK(bt_stream_push(cancelled_stream, "Hello. ", 7, token, &list, &err) == BT_ERR_CANCELLED);
    CHECK(bt_stream_state(cancelled_stream) == BT_STREAM_CANCELLED);
    bt_stream_destroy(cancelled_stream);

    bt_cancel_token_destroy(token);
    bt_error_clear(&err);
    bt_translator_destroy(translator);
}

static bt_status_t overflow_translate(void* user_data, const char* text, size_t text_len,
                                      const char* src, const char* dst, char* out_buf,
                                      size_t out_cap, size_t* out_written) {
    (void)user_data;
    (void)text;
    (void)text_len;
    (void)src;
    (void)dst;
    (void)out_buf;
    (void)out_cap;
    *out_written = SIZE_MAX;
    return BT_ERR_INSUFFICIENT_MEMORY;
}

static void test_uninit_error_and_overflow(void) {
    /* Deliberately fill bt_error_t with garbage bytes to verify C API never frees on entry. */
    bt_error_t err;
    memset(&err, 0xA5, sizeof(err));

    bt_language_detection_result_t det = {0};
    CHECK(bt_detect_language("Hello world, this is English.", 29, &det, &err) == BT_OK);
    CHECK(err.status == BT_OK && err.message == NULL && err.engine_id == NULL);
    bt_language_detection_result_free(&det);

    /* Adversarial callback requesting SIZE_MAX output must fail cleanly without overflow/OOM. */
    bt_engine_vtable_t vtable;
    memset(&vtable, 0, sizeof(vtable));
    vtable.struct_size = sizeof(vtable);
    vtable.engine_id = "overflow-mock";
    vtable.model_version = "1";
    vtable.supports = mock_supports;
    vtable.translate = overflow_translate;

    bt_engine_t* engine = NULL;
    bt_error_t err2 = BT_ERROR_INIT;
    CHECK(bt_engine_create(&vtable, &engine, &err2) == BT_OK);
    bt_translator_t* translator = NULL;
    CHECK(bt_translator_create(engine, NULL, NULL, &translator, &err2) == BT_OK);
    bt_engine_destroy(engine);

    bt_translation_result_t res = {0};
    CHECK(bt_translator_translate(translator, "Hi", 2, "en", "pl", NULL, NULL, &res, &err2) ==
          BT_ERR_TRANSLATION_FAILED);
    bt_error_clear(&err2);
    bt_translator_destroy(translator);
}

static void test_coverage_defaults_and_edge_cases(void) {
    bt_translator_config_t tcfg = bt_translator_config_default();
    CHECK(tcfg.max_input_bytes > 0 && tcfg.max_output_bytes > 0);
    bt_cache_config_t ccfg = bt_cache_config_default();
    CHECK(ccfg.max_entries > 0 && ccfg.max_bytes > 0);
    bt_stream_options_t sopts = bt_stream_options_default();
    CHECK(sopts.max_buffer_bytes > 0);

    /* Null/empty edge cases */
    bt_glossary_t* g = NULL;
    bt_error_t err = BT_ERROR_INIT;
    CHECK(bt_glossary_create("en", NULL, &g, &err) == BT_ERR_INVALID_ARGUMENT);
    bt_error_clear(&err);

    mock_ctx_t ctx = {0};
    bt_engine_t* engine = make_mock_engine(&ctx);
    bt_translator_t* translator = NULL;
    CHECK(bt_translator_create(engine, &tcfg, NULL, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    /* NULL text with len 0 succeeds (empty no-op), NULL text with len > 0 fails */
    bt_translation_result_t res = {0};
    CHECK(bt_translator_translate(translator, NULL, 0, "en", "pl", NULL, NULL, &res, &err) ==
          BT_OK);
    CHECK(strcmp(res.text, "") == 0);
    bt_translation_result_free(&res);
    CHECK(bt_translator_translate(translator, NULL, 3, "en", "pl", NULL, NULL, &res, &err) ==
          BT_ERR_INVALID_ARGUMENT);
    bt_error_clear(&err);

    /* Session stream + cancel + buffered_bytes */
    bt_session_t* session = NULL;
    CHECK(bt_session_create(translator, "en", "pl", NULL, &session, &err) == BT_OK);
    bt_stream_t* stream = NULL;
    CHECK(bt_session_create_stream(session, &sopts, &stream, &err) == BT_OK);
    bt_translation_result_list_t list = {0};
    CHECK(bt_stream_push(stream, "Pending", 7, NULL, &list, &err) == BT_OK);
    CHECK(bt_stream_buffered_bytes(stream) == 7);
    bt_translation_result_list_free(&list);
    bt_stream_cancel(stream);
    CHECK(bt_stream_state(stream) == BT_STREAM_CANCELLED);
    CHECK(bt_stream_buffered_bytes(stream) == 0);
    bt_stream_destroy(stream);
    bt_session_destroy(session);
    bt_translator_destroy(translator);
}

static void test_session_stream_cache_override(void) {
    mock_ctx_t ctx = {0};
    ctx.prefix = "TR:";
    bt_engine_t* engine = make_mock_engine(&ctx);

    bt_cache_t* cache = NULL;
    bt_error_t err = BT_ERROR_INIT;
    CHECK(bt_cache_create(NULL, &cache, &err) == BT_OK);

    bt_translator_t* translator = NULL;
    CHECK(bt_translator_create(engine, NULL, cache, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    /* Session has use_cache = true */
    bt_translation_options_t sess_opts = bt_translation_options_default();
    sess_opts.use_cache = true;
    bt_session_t* session = NULL;
    CHECK(bt_session_create(translator, "en", "pl", &sess_opts, &session, &err) == BT_OK);

    /* Prime cache via session */
    bt_translation_result_t r1 = {0};
    CHECK(bt_session_translate(session, "Hello.", 6, NULL, &r1, &err) == BT_OK);
    CHECK(!r1.from_cache && ctx.calls == 1);
    bt_translation_result_free(&r1);

    /* Create session stream with explicit override_use_cache = true, use_cache = false */
    bt_stream_options_t sopts = bt_stream_options_default();
    sopts.override_use_cache = true;
    sopts.translation_options.use_cache = false;
    bt_stream_t* stream = NULL;
    CHECK(bt_session_create_stream(session, &sopts, &stream, &err) == BT_OK);

    bt_translation_result_list_t list = {0};
    CHECK(bt_stream_push(stream, "Hello. ", 7, NULL, &list, &err) == BT_OK);
    CHECK(list.count == 1 && !list.items[0].from_cache);
    CHECK(ctx.calls == 2);
    bt_translation_result_list_free(&list);
    CHECK(bt_stream_finish(stream, NULL, &list, &err) == BT_OK);
    bt_translation_result_list_free(&list);
    bt_stream_destroy(stream);
    bt_session_destroy(session);

    /* Session with use_cache = false: bt_stream_options_default() (override_use_cache = false)
     * must INHERIT use_cache = false even when changing max_buffer_bytes (BRZ-28). */
    sess_opts.use_cache = false;
    bt_session_t* nocache_session = NULL;
    CHECK(bt_session_create(translator, "en", "pl", &sess_opts, &nocache_session, &err) == BT_OK);

    bt_stream_options_t inherit_opts = bt_stream_options_default();
    inherit_opts.max_buffer_bytes = 2048;
    CHECK(!inherit_opts.override_use_cache);
    bt_stream_t* inherit_stream = NULL;
    CHECK(bt_session_create_stream(nocache_session, &inherit_opts, &inherit_stream, &err) == BT_OK);
    CHECK(bt_stream_push(inherit_stream, "Hello. ", 7, NULL, &list, &err) == BT_OK);
    CHECK(list.count == 1 && !list.items[0].from_cache);
    CHECK(ctx.calls == 3);
    bt_translation_result_list_free(&list);
    CHECK(bt_stream_finish(inherit_stream, NULL, &list, &err) == BT_OK);
    bt_translation_result_list_free(&list);
    bt_stream_destroy(inherit_stream);

    /* Explicit override_use_cache = true, use_cache = true on no-cache session hits cache */
    bt_stream_options_t enable_opts = bt_stream_options_default();
    enable_opts.override_use_cache = true;
    enable_opts.translation_options.use_cache = true;
    bt_stream_t* enable_stream = NULL;
    CHECK(bt_session_create_stream(nocache_session, &enable_opts, &enable_stream, &err) == BT_OK);
    CHECK(bt_stream_push(enable_stream, "Hello. ", 7, NULL, &list, &err) == BT_OK);
    CHECK(list.count == 1 && list.items[0].from_cache);
    CHECK(ctx.calls == 3);
    bt_translation_result_list_free(&list);
    CHECK(bt_stream_finish(enable_stream, NULL, &list, &err) == BT_OK);
    bt_translation_result_list_free(&list);
    bt_stream_destroy(enable_stream);
    bt_session_destroy(nocache_session);

    /* C ABI match_whole_word via bt_glossary_add_rule_ex() combined with HTML placeholders */
    bt_glossary_t* wg = NULL;
    CHECK(bt_glossary_create("en", "pl", &wg, &err) == BT_OK);
    CHECK(bt_glossary_add_rule_ex(wg, "HP", "PŻ", true, true, &err) == BT_OK);
    bt_translation_options_t wg_opts = bt_translation_options_default();
    wg_opts.glossary = wg;
    wg_opts.placeholder_protection.enabled = true;
    wg_opts.use_cache = false;
    const char* wg_in = "PHP <b>HP</b>";
    bt_translation_result_t wg_res = {0};
    CHECK(bt_translator_translate(translator, wg_in, strlen(wg_in), "en", "pl", &wg_opts, NULL,
                                  &wg_res, &err) == BT_OK);
    CHECK(strcmp(wg_res.text, "TR:PHP <b>PŻ</b>") == 0);
    bt_translation_result_free(&wg_res);
    bt_glossary_destroy(wg);
    bt_translator_destroy(translator);
    bt_cache_destroy(cache);
}

static bt_status_t bad_len_translate(void* user_data, const char* text, size_t text_len,
                                     const char* src, const char* dst, char* out_buf,
                                     size_t out_cap, size_t* out_written) {
    (void)user_data;
    (void)text;
    (void)text_len;
    (void)src;
    (void)dst;
    (void)out_buf;
    /* Deliberately report written == out_cap (no room for trailing NUL) -> must be rejected. */
    *out_written = out_cap;
    return BT_OK;
}

static void test_audit_abi_hardening(void) {
    mock_ctx_t ctx = {0};
    bt_engine_t* engine = make_mock_engine(&ctx);
    bt_error_t err = BT_ERROR_INIT;

    /* H4: struct_size validation rejects zeroed/mismatched structs */
    {
        bt_engine_vtable_t bad_vt;
        memset(&bad_vt, 0, sizeof(bad_vt));
        bad_vt.engine_id = "bad";
        bad_vt.supports = mock_supports;
        bad_vt.translate = mock_translate;
        bt_engine_t* out_eng = (bt_engine_t*)(uintptr_t)0x1;
        CHECK(bt_engine_create(&bad_vt, &out_eng, &err) == BT_ERR_INVALID_ARGUMENT);
        CHECK(out_eng == NULL); /* Low #4: out param zeroed on error */
        bt_error_clear(&err);

        bt_translator_config_t bad_tcfg = {0};
        bt_translator_t* out_tr = (bt_translator_t*)(uintptr_t)0x1;
        CHECK(bt_translator_create(engine, &bad_tcfg, NULL, &out_tr, &err) ==
              BT_ERR_INVALID_ARGUMENT);
        CHECK(out_tr == NULL);
        bt_error_clear(&err);

        bt_cache_config_t bad_ccfg = {0};
        bt_cache_t* out_cache = (bt_cache_t*)(uintptr_t)0x1;
        CHECK(bt_cache_create(&bad_ccfg, &out_cache, &err) == BT_ERR_INVALID_ARGUMENT);
        CHECK(out_cache == NULL);
        bt_error_clear(&err);
    }

    bt_translator_config_t tcfg = bt_translator_config_default();
    tcfg.max_input_bytes = 256;
    bt_translator_t* translator = NULL;
    CHECK(bt_translator_create(engine, &tcfg, NULL, &translator, &err) == BT_OK);
    bt_engine_destroy(engine);

    /* H2: oversized text_len rejected BEFORE allocation */
    {
        bt_translation_result_t res;
        memset(&res, 0xA5, sizeof(res));
        CHECK(bt_translator_translate(translator, "short", 1024 * 1024, "en", "pl", NULL, NULL,
                                      &res, &err) == BT_ERR_INPUT_TOO_LARGE);
        CHECK(res.text == NULL && res.text_len == 0);
        bt_error_clear(&err);
    }

    /* AUD-05: embedded NUL byte in valid UTF-8 preserved via text_len + trailing NUL */
    {
        const char bin_utf8[7] = {'a', 'b', 'c', '\0', 'd', 'e', 'f'};
        bt_translation_result_t res = {0};
        CHECK(bt_translator_translate(translator, bin_utf8, sizeof(bin_utf8), "en", "pl", NULL,
                                      NULL, &res, &err) == BT_OK);
        CHECK(res.text_len == 7);
        CHECK(memcmp(res.text, bin_utf8, 7) == 0);
        CHECK(res.text[7] == '\0');
        bt_translation_result_free(&res);
    }

    /* AUD-03: printf tokens (%s, %1$d) and custom_literals in C ABI */
    {
        const char* lits[2] = {"[[HERO]]", "XP+"};
        bt_translation_options_t opts = bt_translation_options_default();
        opts.placeholder_protection.enabled = true;
        opts.placeholder_protection.protect_printf_tokens = true;
        opts.placeholder_protection.custom_literals = lits;
        opts.placeholder_protection.custom_literal_count = 2;

        const char* in = "[[HERO]] gained %1$d XP+ for %s!";
        bt_translation_result_t res = {0};
        CHECK(bt_translator_translate(translator, in, strlen(in), "en", "pl", &opts, NULL, &res,
                                      &err) == BT_OK);
        CHECK(res.text_len == strlen(in) && strcmp(res.text, in) == 0);
        bt_translation_result_free(&res);

        /* Null custom_literals with non-zero count must fail */
        opts.placeholder_protection.custom_literals = NULL;
        opts.placeholder_protection.custom_literal_count = 1;
        CHECK(bt_translator_translate(translator, in, strlen(in), "en", "pl", &opts, NULL, &res,
                                      &err) == BT_ERR_INVALID_ARGUMENT);
        bt_error_clear(&err);

        /* Bad options struct_size must fail */
        bt_translation_options_t bad_opts = {0};
        CHECK(bt_translator_translate(translator, "Hi", 2, "en", "pl", &bad_opts, NULL, &res,
                                      &err) == BT_ERR_INVALID_ARGUMENT);
        bt_error_clear(&err);
    }

    /* AUD-16: callback reporting written == out_cap (no room for NUL) rejected */
    {
        bt_engine_vtable_t bad_len_vt;
        memset(&bad_len_vt, 0, sizeof(bad_len_vt));
        bad_len_vt.struct_size = sizeof(bad_len_vt);
        bad_len_vt.engine_id = "bad-len";
        bad_len_vt.model_version = "1";
        bad_len_vt.supports = mock_supports;
        bad_len_vt.translate = bad_len_translate;
        bt_engine_t* bad_eng = NULL;
        CHECK(bt_engine_create(&bad_len_vt, &bad_eng, &err) == BT_OK);
        bt_translator_t* bad_tr = NULL;
        CHECK(bt_translator_create(bad_eng, NULL, NULL, &bad_tr, &err) == BT_OK);
        bt_engine_destroy(bad_eng);

        bt_translation_result_t res = {0};
        CHECK(bt_translator_translate(bad_tr, "Hi", 2, "en", "pl", NULL, NULL, &res, &err) ==
              BT_ERR_INTERNAL_ERROR);
        bt_error_clear(&err);
        bt_translator_destroy(bad_tr);
    }

    bt_translator_destroy(translator);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    if (strcmp(argv[1], "basic_and_version") == 0) {
        test_basic_and_version();
        return 0;
    }
    if (strcmp(argv[1], "validation_and_errors") == 0) {
        test_validation_and_errors();
        return 0;
    }
    if (strcmp(argv[1], "glossary_and_placeholders") == 0) {
        test_glossary_and_placeholders();
        return 0;
    }
    if (strcmp(argv[1], "cache_and_session") == 0) {
        test_cache_and_session();
        return 0;
    }
    if (strcmp(argv[1], "streaming_and_cancellation") == 0) {
        test_streaming_and_cancellation();
        return 0;
    }
    if (strcmp(argv[1], "uninit_error_and_overflow") == 0) {
        test_uninit_error_and_overflow();
        return 0;
    }
    if (strcmp(argv[1], "coverage_defaults_and_edge_cases") == 0) {
        test_coverage_defaults_and_edge_cases();
        return 0;
    }
    if (strcmp(argv[1], "session_stream_cache_override") == 0) {
        test_session_stream_cache_override();
        return 0;
    }
    if (strcmp(argv[1], "audit_abi_hardening") == 0) {
        test_audit_abi_hardening();
        return 0;
    }
    return 2;
}
