#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <system_error>

#include "PlatformUtils.h"

namespace CommonUtils
{
    class DirectoryProgressEstimate
    {
    public:
        explicit DirectoryProgressEstimate(const std::filesystem::path& root, int maxDepth = 4)
        {
            std::filesystem::path base = root;
            for (int level = 0; level < 4 && level < maxDepth; ++level) {
                std::size_t folders = 0;
                std::filesystem::path only;
                std::error_code ec;
                for (std::filesystem::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
                    std::error_code typeError;
                    if (it->is_directory(typeError) && !PlatformUtils::IsLinkOrReparsePoint(it->path())) {
                        if (++folders == 1) only = it->path();
                    }
                }
                if (ec || folders == 0) return;
                _depth = level;
                _total = folders;
                if (folders > 1) return;
                base = only;
            }
        }

        bool HasEstimate() const { return _total != 0; }

        std::optional<double> Enter(int entryDepth)
        {
            if (entryDepth != _depth || _total == 0) return std::nullopt;
            if (_started < _total) ++_started;
            return static_cast<double>(_started) / _total;
        }

    private:
        int _depth = -1;
        std::size_t _total = 0;
        std::size_t _started = 0;
    };
}
