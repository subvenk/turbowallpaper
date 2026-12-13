#pragma once

#include "models.hpp"

#include <span>
#include <stop_token>

namespace turbo {

// Called on the library's MTA worker, with Media Foundation already running.
void analyze(LibraryItem& item, const std::filesystem::path& cache_dir, std::stop_token stop);

namespace analysis {
std::array<unsigned, 5> palette(std::span<const unsigned> rgb);
void trim_cache(const std::filesystem::path& dir, uintmax_t budget = 256ull * 1024 * 1024,
                std::wstring_view extension = L".jpg");
}

} // namespace turbo
