#include "aipa/index/hash.hpp"
#include "aipa/performance/bounded_executor.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <iterator>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

bool parse_positive(const char* text, std::uint64_t& value) {
    try {
        const std::string input(text);
        std::size_t consumed = 0;
        const auto parsed = std::stoull(input, &consumed, 10);
        if (consumed != input.size() || parsed == 0U) return false;
        value = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

std::uint64_t peak_rss_bytes() {
    rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) return 0U;
#if defined(__linux__)
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024U;
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss);
#endif
}

std::string format_mib(const std::uint64_t bytes) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2)
        << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MiB";
    return out.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "Usage: aipa_benchmark <file-count> <bytes-per-file> <workers:1-4>\n"
                  << "Example: aipa_benchmark 1000 20480 2\n";
        return 2;
    }

    std::uint64_t file_count = 0U;
    std::uint64_t bytes_per_file = 0U;
    std::uint64_t worker_count = 0U;
    if (!parse_positive(argv[1], file_count) || !parse_positive(argv[2], bytes_per_file) ||
        !parse_positive(argv[3], worker_count) || file_count > 100'000U ||
        bytes_per_file > 16U * 1024U * 1024U || worker_count > aipa::BoundedExecutor::kMaxWorkers) {
        std::cerr << "Invalid arguments: files <= 100000, bytes/file <= 16 MiB, workers in [1,4].\n";
        return 2;
    }

    std::string template_data(static_cast<std::size_t>(bytes_per_file), 'x');
    if (!template_data.empty()) template_data.back() = '\n';
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) /
        ("aipa-benchmark-" + std::to_string(::getpid()) + "-" +
         std::to_string(Clock::now().time_since_epoch().count()));
    if (ec || !fs::create_directory(root, ec) || ec) {
        std::cerr << "Unable to create benchmark fixture: " << ec.message() << '\n';
        return 1;
    }
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{root};

    const auto fixture_start = Clock::now();
    std::vector<fs::path> paths;
    paths.reserve(static_cast<std::size_t>(file_count));
    for (std::uint64_t i = 0; i < file_count; ++i) {
        std::ostringstream name;
        name << "file-" << std::setw(6) << std::setfill('0') << i << ".txt";
        const fs::path path = root / name.str();
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output || !output.write(template_data.data(), static_cast<std::streamsize>(template_data.size()))) {
            std::cerr << "Unable to write benchmark fixture: " << path << '\n';
            return 1;
        }
        paths.push_back(path);
    }
    const auto fixture_end = Clock::now();

    const auto enumerate_start = Clock::now();
    std::uint64_t enumerated = 0U;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (fs::is_regular_file(status) && !fs::is_symlink(status)) ++enumerated;
    }
    const auto enumerate_end = Clock::now();
    if (ec) {
        std::cerr << "Unable to enumerate benchmark fixture: " << ec.message() << '\n';
        return 1;
    }

    std::vector<std::string> digests(paths.size());
    std::vector<std::uint64_t> sizes(paths.size(), 0U);
    const auto read_start = Clock::now();
    try {
        aipa::BoundedExecutor::parallel_for(paths.size(), static_cast<std::size_t>(worker_count),
            [&](const std::size_t index) {
                std::ifstream input(paths[index], std::ios::binary);
                if (!input) throw std::runtime_error("open failed: " + paths[index].string());
                std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
                if (!input.eof() && input.fail()) throw std::runtime_error("read failed: " + paths[index].string());
                sizes[index] = static_cast<std::uint64_t>(content.size());
                digests[index] = aipa::sha256(content);
            });
    } catch (const std::exception& error) {
        std::cerr << "Benchmark read failed: " << error.what() << '\n';
        return 1;
    }
    const auto read_end = Clock::now();

    std::uint64_t bytes_read = 0U;
    for (const auto size : sizes) bytes_read += size;
    const auto millis = [](const auto duration) {
        return std::chrono::duration<double, std::milli>(duration).count();
    };
    const double read_seconds = std::chrono::duration<double>(read_end - read_start).count();
    const double throughput = read_seconds > 0.0
        ? static_cast<double>(bytes_read) / read_seconds / (1024.0 * 1024.0) : 0.0;

    std::cout << "AIPA reproducible file-read benchmark\n"
              << "Fixture files:      " << file_count << '\n'
              << "Bytes per file:     " << bytes_per_file << '\n'
              << "Fixture bytes:      " << bytes_read << " (" << format_mib(bytes_read) << ")\n"
              << "Workers:            " << worker_count << '\n'
              << "Files enumerated:   " << enumerated << '\n'
              << "Files opened:       " << file_count << '\n'
              << "Bytes read:         " << bytes_read << '\n'
              << "Fixture generation: " << std::fixed << std::setprecision(2) << millis(fixture_end - fixture_start) << " ms\n"
              << "Enumeration:        " << millis(enumerate_end - enumerate_start) << " ms\n"
              << "Read + SHA-256:     " << millis(read_end - read_start) << " ms\n"
              << "Throughput:         " << throughput << " MiB/s\n"
              << "Peak RSS:           " << format_mib(peak_rss_bytes()) << '\n';
    return enumerated == file_count && bytes_read == file_count * bytes_per_file ? 0 : 1;
}
