# C11 ABI Guide (`bindings/c/breezly.h`)

[← Back to README](../README.md)

`Breezly::C` exposes the full translation pipeline through a flat C11 header
(`bindings/c/breezly.h`) with opaque handles, explicit ownership, and no C++ exceptions crossing
the ABI boundary.

## Ownership & Error Cleanup Rules

- Initialize every `bt_error_t` with `BT_ERROR_INIT` and always free populated errors with
  `bt_error_clear(&err)` before returning or reusing `err`.
- Every `bt_*_create()` handle has a matching `bt_*_destroy()` (all destroy functions accept
  `NULL`).
- Free output payloads with `bt_translation_result_free()`, `bt_translation_result_list_free()`,
  or `bt_language_detection_result_free()`.
- Every extensible input struct (`bt_translator_config_t`, `bt_cache_config_t`,
  `bt_placeholder_options_t`, `bt_translation_options_t`, `bt_stream_options_t`,
  `bt_engine_vtable_t`) carries `size_t struct_size` as its first member. Always initialize option
  structs via `bt_*_default()` (and set `.struct_size = sizeof(bt_engine_vtable_t)` on vtables).
- `bt_translation_result_t` exposes both `char* text` (always NUL-terminated) and `size_t text_len`
  so valid UTF-8 outputs containing embedded NUL bytes are preserved without truncation.

## Minimal C11 Example (Custom Engine + Glossary + Cache)

```c
#include <stdio.h>
#include <string.h>
#include "breezly.h"

static bool my_supports(void* ud, const char* src, const char* dst) {
    (void)ud;
    return strcmp(src, "en") == 0 && strcmp(dst, "pl") == 0;
}

static bt_status_t my_translate(void* ud, const char* text, size_t len,
                                const char* src, const char* dst,
                                char* out_buf, size_t out_cap, size_t* out_written) {
    (void)ud; (void)src; (void)dst;
    *out_written = len;
    if (!out_buf || out_cap <= len) {
        return BT_ERR_INSUFFICIENT_MEMORY; /* adapter grows buffer and retries */
    }
    memcpy(out_buf, text, len);
    out_buf[len] = '\0';
    return BT_OK;
}

int main(void) {
    bt_error_t err = BT_ERROR_INIT;
    bt_engine_vtable_t vt = {
        .struct_size = sizeof(bt_engine_vtable_t),
        .engine_id = "my_c_engine",
        .model_version = "1.0",
        .max_input_bytes = 0,
        .supports = my_supports,
        .translate = my_translate,
        .destroy_user_data = NULL,
        .user_data = NULL,
    };

    bt_engine_t* engine = NULL;
    bt_cache_t* cache = NULL;
    bt_translator_t* translator = NULL;
    bt_cache_config_t cache_cfg = bt_cache_config_default();

    if (bt_engine_create(&vt, &engine, &err) != BT_OK ||
        bt_cache_create(&cache_cfg, &cache, &err) != BT_OK ||
        bt_translator_create(engine, NULL, cache, &translator, &err) != BT_OK) {
        fprintf(stderr, "Init failed: %s\n", err.message ? err.message : "unknown");
        bt_error_clear(&err);
        goto cleanup;
    }

    bt_translation_options_t opts = bt_translation_options_default();
    opts.placeholder_protection.enabled = true;

    bt_translation_result_t res = {0};
    const char* input = "Hello {hero}!";
    if (bt_translator_translate(translator, input, strlen(input), "en", "pl",
                                &opts, NULL, &res, &err) == BT_OK) {
        printf("%.*s (cache=%d)\n", (int)res.text_len, res.text, res.from_cache);
        bt_translation_result_free(&res);
    } else {
        bt_error_clear(&err);
    }

cleanup:
    bt_translator_destroy(translator);
    bt_cache_destroy(cache);
    bt_engine_destroy(engine);
    return 0;
}
```

## Thread Safety Summary

- **Thread-safe:** `bt_translator_translate()`, `bt_session_translate()`, `bt_detect_language()`,
  `bt_cache_*()`, and `bt_cancel_token_cancel()` / `bt_cancel_token_is_cancelled()`.
- **Not thread-safe for concurrent mutation:** do not call `bt_glossary_add_rule*()` while another
  thread is passing that glossary into `bt_translator_translate()`, `bt_session_create()`, or
  `bt_stream_create()` (sessions and streams snapshot rules on creation).
- **Single-threaded:** `bt_stream_push()`, `bt_stream_finish()`, `bt_stream_cancel()` on a single
  `bt_stream_t*` handle (use `bt_cancel_token_cancel()` from another thread for async cancellation).

## Shared Library & Symbol Isolation (`Breezly::CShared`)

Enable `-DBREEZLY_BUILD_SHARED=ON` to build `libbreezly_c.so` / `libbreezly_c.dylib` /
`breezly_c.dll` (CMake target `Breezly::CShared`, `SOVERSION 0` during `0.x`):

- **Linux / Android (ELF):** links with `--version-script=bindings/c/breezly_c.version` and
  `--exclude-libs,ALL`, exporting strictly the 40 public `bt_*` symbols.
- **macOS / Apple (Mach-O):** links with `-exported_symbols_list` (`bindings/c/breezly_c.exports`).
- **Windows (DLL):** defines `BREEZLY_C_SHARED` automatically via `Breezly::CShared` (import
  library named `breezly_c_dll.lib` to avoid colliding with static `breezly_c.lib`).
