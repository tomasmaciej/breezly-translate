#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace breezly::bench {

// Prevents the compiler from optimizing away benchmark results without platform-specific asm.
template <typename T>
inline void do_not_optimize(const T& value) noexcept {
    volatile const void* sink = static_cast<const void*>(&value);
    (void)sink;
}

inline void do_not_optimize(std::size_t value) noexcept {
    volatile std::size_t sink = value;
    (void)sink;
}

struct BenchmarkResult {
    std::string name;
    std::size_t iterations = 0;
    std::size_t bytes_per_iter = 0;
    double mean_us = 0.0;
    double p50_us = 0.0;
    double p95_us = 0.0;
    double p99_us = 0.0;
    double ops_per_sec = 0.0;
    double mb_per_sec = 0.0;
};

struct RunnerConfig {
    std::string filter;
    std::size_t override_iters = 0;
    bool json_output = false;
};

inline double percentile(const std::vector<double>& sorted, double p) noexcept {
    if (sorted.empty()) {
        return 0.0;
    }
    const double idx = (p / 100.0) * static_cast<double>(sorted.size() - 1);
    const auto lo = static_cast<std::size_t>(std::floor(idx));
    const auto hi = static_cast<std::size_t>(std::ceil(idx));
    if (lo == hi) {
        return sorted[lo];
    }
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

template <typename Fn>
BenchmarkResult run_benchmark(std::string name, std::size_t default_iters,
                              std::size_t bytes_per_iter, const RunnerConfig& cfg, Fn&& fn) {
    const std::size_t iters = cfg.override_iters > 0 ? cfg.override_iters : default_iters;
    const std::size_t warmup = std::max<std::size_t>(3, std::min<std::size_t>(iters / 10, 50));

    for (std::size_t i = 0; i < warmup; ++i) {
        fn();
    }

    std::vector<double> samples_us;
    samples_us.reserve(iters);

    const auto total_start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < iters; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const auto t1 = std::chrono::steady_clock::now();
        const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
        samples_us.push_back(us);
    }
    const auto total_end = std::chrono::steady_clock::now();
    const double total_sec = std::chrono::duration<double>(total_end - total_start).count();

    std::sort(samples_us.begin(), samples_us.end());
    double sum_us = 0.0;
    for (double s : samples_us) {
        sum_us += s;
    }

    BenchmarkResult res;
    res.name = std::move(name);
    res.iterations = iters;
    res.bytes_per_iter = bytes_per_iter;
    res.mean_us = sum_us / static_cast<double>(iters);
    res.p50_us = percentile(samples_us, 50.0);
    res.p95_us = percentile(samples_us, 95.0);
    res.p99_us = percentile(samples_us, 99.0);
    res.ops_per_sec = total_sec > 0.0 ? static_cast<double>(iters) / total_sec : 0.0;
    if (bytes_per_iter > 0 && total_sec > 0.0) {
        const double total_mb =
            (static_cast<double>(bytes_per_iter) * static_cast<double>(iters)) / (1024.0 * 1024.0);
        res.mb_per_sec = total_mb / total_sec;
    }
    return res;
}

inline void print_table(const std::vector<BenchmarkResult>& results) {
    std::cout << std::left << std::setw(42) << "Benchmark" << std::right << std::setw(9) << "Iters"
              << std::setw(11) << "p50 (us)" << std::setw(11) << "p95 (us)" << std::setw(11)
              << "p99 (us)" << std::setw(13) << "ops/s" << std::setw(12) << "MB/s" << '\n';
    std::cout << std::string(109, '-') << '\n';
    std::cout << std::fixed << std::setprecision(2);
    for (const auto& r : results) {
        std::cout << std::left << std::setw(42) << r.name << std::right << std::setw(9)
                  << r.iterations << std::setw(11) << r.p50_us << std::setw(11) << r.p95_us
                  << std::setw(11) << r.p99_us << std::setw(13) << std::setprecision(0)
                  << r.ops_per_sec << std::setprecision(1);
        if (r.bytes_per_iter > 0) {
            std::cout << std::setw(12) << r.mb_per_sec;
        } else {
            std::cout << std::setw(12) << "-";
        }
        std::cout << std::setprecision(2) << '\n';
    }
}

inline std::string escape_json_string(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (char ch : input) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':
                out.append("\\\"");
                break;
            case '\\':
                out.append("\\\\");
                break;
            case '\b':
                out.append("\\b");
                break;
            case '\f':
                out.append("\\f");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

inline void print_json(const std::vector<BenchmarkResult>& results) {
    std::cout << std::fixed << std::setprecision(3) << "[\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        std::cout << "  {\"name\": \"" << escape_json_string(r.name)
                  << "\", \"iterations\": " << r.iterations
                  << ", \"bytes_per_iter\": " << r.bytes_per_iter << ", \"mean_us\": " << r.mean_us
                  << ", \"p50_us\": " << r.p50_us << ", \"p95_us\": " << r.p95_us
                  << ", \"p99_us\": " << r.p99_us << ", \"ops_per_sec\": " << r.ops_per_sec
                  << ", \"mb_per_sec\": " << r.mb_per_sec << "}";
        if (i + 1 < results.size()) {
            std::cout << ',';
        }
        std::cout << '\n';
    }
    std::cout << "]\n";
}

}  // namespace breezly::bench
