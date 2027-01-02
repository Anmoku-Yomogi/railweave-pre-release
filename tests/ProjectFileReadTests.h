#pragma once

#include "AtomicFileWriterTests.h"
#include "core/ProjectFileRead.h"

#include <sstream>

namespace topodia::test_support::project_read {

using namespace atomic_save;
using persistence::detail::guardProjectLoad;
using persistence::detail::readProjectStream;

enum class Fault { Seek, Tell, Huge, Rewind, Short, Grow, Read, Tail };

class ChangingFile final : public std::stringbuf {
public:
    ChangingFile(const std::string& bytes, Fault fault)
        : std::stringbuf(bytes + (fault == Fault::Grow ? " " : ""), std::ios::in), fault_(fault) {}

private:
    Fault fault_;
    bool measured_ = false;

    pos_type seekoff(off_type offset, std::ios::seekdir dir, std::ios::openmode mode) override {
        if (dir == std::ios::end && fault_ == Fault::Seek) return pos_type(-1);
        if (dir == std::ios::beg && fault_ == Fault::Huge) return pos_type(-1);
        if (dir == std::ios::beg && !offset && fault_ == Fault::Rewind) return pos_type(-1);
        const auto position = std::stringbuf::seekoff(offset, dir, mode);
        if (dir == std::ios::cur && !measured_) {
            measured_ = true;
            if (fault_ == Fault::Tell) return pos_type(-1);
            if (fault_ == Fault::Huge) return pos_type((std::numeric_limits<off_type>::max)());
            if (fault_ == Fault::Grow) return position - off_type(1);
        }
        return position;
    }

    std::streamsize xsgetn(char* target, std::streamsize count) override {
        if (fault_ == Fault::Read) throw std::ios_base::failure("read error");
        return std::stringbuf::xsgetn(target, count - (fault_ == Fault::Short ? 1 : 0));
    }

    int_type underflow() override {
        if (fault_ == Fault::Tail && gptr() == egptr()) throw std::ios_base::failure("tail error");
        return std::stringbuf::underflow();
    }
};

inline void run() {
    TestFiles files;
    const auto path = files.project.u8string();
    assert(ProjectParser::loadFromFile("").errorCode == "INVALID_PATH");
    assert(ProjectParser::loadFromFile(path).errorCode == "IO_OPEN_FAILED");
    auto doc = revision(u8"読み込み");
    const auto added = doc.railwayNetwork.addStation({"A", "A", "", 5, ""});
    assert(added.success);
    const auto saved = ProjectWriter::saveToFile(doc, path);
    const auto snapshot = ProjectWriter::saveRecoverySnapshot(doc, path);
    assert(saved.success && snapshot.success);
    const auto original = serialized(doc);
    for (const auto& file : {files.project, files.recovery}) {
        for (bool validate : {true, false}) {
            const auto loaded = ProjectParser::loadFromFile(file.u8string(), validate);
            assert(loaded.success && serialized(loaded.value.document) == original);
            assert(loaded.value.validationIssues.empty() == !validate);
        }
        for (const auto& bad : {std::string{}, original.substr(0, original.size()/2),
                               std::string("invalid"), original + "!"}) {
            seedFile(file, bad);
            const auto failed = ProjectParser::loadFromFile(file.u8string());
            assert(!failed.success && failed.errorCode == "JSON_PARSE_ERROR");
        }
    }
    for (const auto fault : {Fault::Seek, Fault::Tell, Fault::Huge, Fault::Rewind, Fault::Short,
                             Fault::Grow, Fault::Read, Fault::Tail}) {
        // Short read leaves a valid JSON prefix. Growth adds valid trailing whitespace.
        ChangingFile file(original + " ", fault);
        std::istream input(&file);
        const auto failed = guardProjectLoad([&] { return readProjectStream(input, true); });
        assert(!failed.success && (failed.errorCode == "IO_READ_FAILED" ||
               (fault == Fault::Huge && failed.errorCode == "FILE_TOO_LARGE")));
    }
    const auto allocation = guardProjectLoad([]() -> core::OperationResult<persistence::LoadResult> {
        throw std::bad_alloc();
    });
    const auto length = guardProjectLoad([]() -> core::OperationResult<persistence::LoadResult> {
        throw std::length_error("size overflow");
    });
    assert(!allocation.success && allocation.errorCode == "OUT_OF_MEMORY");
    assert(!length.success && length.errorCode == "FILE_TOO_LARGE");
    std::cout << "Project read: paths, recovery, validation, stream faults and resource errors passed!\n";
}

}  // namespace topodia::test_support::project_read
