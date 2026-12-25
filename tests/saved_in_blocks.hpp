#pragma once
// Saves into small blocks and loads out of them. No value has the size of a block, so
// each kind of value is cut somewhere. A block is gone as soon as the next one comes, so
// a reader that keeps a view of it is found.
#include <pineforge/save/value.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace saved_test {

inline constexpr std::size_t kSmallBlock = 61;

struct TakenBlocks final : pineforge::save::Blocks {
    std::string bytes;
    std::string take(std::string_view block) override {
        bytes.append(block);
        return {};
    }
};
struct GivenBlocks final : pineforge::save::BlockSource {
    std::string_view left;
    std::string given;
    std::string next_block(std::string_view& block) override {
        given = std::string(left.substr(0, kSmallBlock));
        left.remove_prefix(given.size());
        block = given;
        return {};
    }
};

// The bytes that `write` writes with the writer that it is handed.
template<class Write>
std::string saved_by(Write write) {
    TakenBlocks blocks;
    pineforge::save::Writer out(blocks, kSmallBlock);
    write(out);
    const std::string rest = out.take();
    return blocks.bytes + rest;
}
// `read` is handed the reader and has to read all of the bytes.
template<class Read>
void loaded_by(const std::string& bytes, Read read) {
    GivenBlocks blocks;
    blocks.left = bytes;
    pineforge::save::Reader in{std::string_view()};
    in.go_on(blocks, bytes.size());
    read(in);
    in.done();
}

} // namespace saved_test
