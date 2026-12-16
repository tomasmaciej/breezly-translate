# Model Providers & Memory Control

[← Back to README](../README.md)

`Breezly::Core` never loads or caches models globally. Instead, `Translator` delegates model
residency, eviction, and concurrency permits to an `IModelProvider`:

```cpp
class IModelProvider {
public:
    virtual ~IModelProvider() = default;
    virtual Result<ModelLease> acquire(const std::shared_ptr<ITranslationEngine>& engine,
                                       const ModelDescriptor& model,
                                       std::stop_token stop = {}) = 0;
};
```

## Built-in Default: `StandaloneModelProvider`

If no provider is passed to `Translator`, `Breezly::Core` creates a `StandaloneModelProvider`:

- **1 resident slot** (switching to another model unloads the previous one before loading the new
  one to cap peak RAM).
- **Exclusive leases** (concurrent callers wait cooperatively and honor `std::stop_token`).
- Zero background threads.

## Writing a Custom Multi-Slot Provider

For games or multi-language apps that want several models resident under a byte budget — or want to
route model loads through an external resource/memory manager — implement `IModelProvider`:

1. **Identity:** key slots by `(engine_id, model_id, version)` from `ModelDescriptor`.
2. **Memory hints:** use the optional hints populated by `ModelManifest` or the engine:
   - `resident_memory_bytes` — steady-state RAM while loaded.
   - `loading_peak_bytes` — temporary peak RAM during `engine->load_model()` (extra load headroom
     is `max(0, loading_peak_bytes - resident_memory_bytes)`).
   - `workspace_memory_bytes` — per-execution scratch RAM held only while a lease is active.
3. **Concurrency:** honor `model.max_concurrency` active leases per slot (or enforce exclusive
   access when integrating with a single-lease external manager).
4. **Lock-free I/O & unloading:** call `engine->load_model()` and destroy evicted
   `std::unique_ptr<ITranslationModel>` instances **outside** internal provider mutexes.
5. **Lifetime via aliasing `ModelLease`:** `ModelLease` wraps a `std::shared_ptr<ITranslationModel>`.
   Construct an aliasing `std::shared_ptr` whose control block owns your internal state/permit so
   active leases safely outlive the provider object:

```cpp
auto control = std::make_shared<MyLeasePermit>(shared_state, slot_key);
std::shared_ptr<ITranslationModel> aliased(std::move(control), raw_model_ptr);
return ModelLease(std::move(aliased));
```

## Reference Example

See [`examples/budgeted_provider_example.cpp`](../examples/budgeted_provider_example.cpp) for a
complete, dependency-free multi-slot LRU `BudgetedLruModelProvider` demonstrating byte-budget
accounting, peak-load shrinking, parallel multi-model execution, LRU eviction outside locks, and
explicit `trim_idle()`.

```bash
cmake -B build/examples -G Ninja -DBREEZLY_BUILD_EXAMPLES=ON
cmake --build build/examples
./build/examples/breezly_budgeted_provider_example
```
