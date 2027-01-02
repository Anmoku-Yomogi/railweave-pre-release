#pragma once

#include "Persistence.h"

#include <cstdint>
#include <istream>
#include <limits>
#include <new>
#include <stdexcept>

namespace topodia::persistence::detail {

inline core::OperationResult<LoadResult> projectReadFailure() {
    return core::OperationResult<LoadResult>::fail("IO_READ_FAILED", "Failed to read project file.");
}

template<class Loader>
core::OperationResult<LoadResult> guardProjectLoad(Loader load) {
    // Even a default LoadResult allocates the network's default section net.
    auto memoryFailure = core::OperationResult<LoadResult>::fail("OUT_OF_MEMORY", "Out of memory.");
    try {
        return load();
    } catch (const std::bad_alloc&) {
        return memoryFailure;
    } catch (const std::length_error&) {
        return core::OperationResult<LoadResult>::fail("FILE_TOO_LARGE", "Project size exceeds capacity.");
    } catch (const std::ios_base::failure&) {
        return projectReadFailure();
    }
}

inline core::OperationResult<LoadResult> readProjectStream(std::istream& input, bool runValidation) {
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (!input || length < 0) return projectReadFailure();
    if (length == 0) {
        return core::OperationResult<LoadResult>::fail("JSON_PARSE_ERROR", "Empty project file.");
    }
    std::string bytes;
    const auto size = static_cast<std::uintmax_t>(length);
    if (size > bytes.max_size() ||
        size > static_cast<std::uintmax_t>((std::numeric_limits<std::streamsize>::max)())) {
        return core::OperationResult<LoadResult>::fail("FILE_TOO_LARGE", "Project size exceeds capacity.");
    }

    // Check the reported end before committing storage, using the same open file throughout.
    input.seekg(length - 1, std::ios::beg);
    if (!input || input.get() == std::istream::traits_type::eof()) return projectReadFailure();
    input.seekg(0, std::ios::beg);
    if (!input || input.tellg() != std::streampos(0)) return projectReadFailure();

    bytes.resize(static_cast<std::size_t>(size));
    const auto count = static_cast<std::streamsize>(size);
    input.read(bytes.data(), count);
    if (!input || input.gcount() != count) return projectReadFailure();
    if (input.peek() != std::istream::traits_type::eof() || !input.eof() || input.fail()) {
        return projectReadFailure();
    }
    return ProjectParser::parseFromString(bytes, runValidation);
}

}  // namespace topodia::persistence::detail
