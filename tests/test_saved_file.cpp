// The file of a saved state: what was written comes back, and a file that is
// not whole, not the right one or not read whole is refused with its reason.
#include "saved_and_played_on.hpp"

#include <pineforge/save/file.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace saved_test;
namespace save = pineforge::save;

struct Run {
    std::vector<double> prices;
    std::shared_ptr<std::string> name, again;
};
const save::FileHead kHead{"the build", "the settings", 1234567, 0xfedcba9876543210u};

std::string file_of(const Run& run, save::FileWriter::Write write = {}) {
    save::FileWriter file(kHead, std::move(write));
    file.part("prices", [&](save::Writer& out) { save::write(out, run.prices); });
    file.part("name", [&](save::Writer& out) { save::write(out, run.name); });
    file.part("again", [&](save::Writer& out) { save::write(out, run.again); });
    return file.finish();
}
Run loaded(save::FileReader& file) {
    Run run;
    file.require("the build", "the settings");
    file.part("prices", [&](save::Reader& in) { save::read(in, run.prices); });
    file.part("name", [&](save::Reader& in) { save::read(in, run.name); });
    file.part("again", [&](save::Reader& in) { save::read(in, run.again); });
    file.done();
    return run;
}

// The reason why `act` is refused, or nothing.
template<class Act>
std::string reason(Act act) {
    try {
        act();
    } catch (const save::Refused& refused) {
        return refused.what();
    }
    return {};
}
void says(const std::string& reason, const std::string& word) {
    expect(reason.find(word) != std::string::npos, "the reason \"" + reason + "\" does not say \"" + word + "\"");
}

void in_memory() {
    Run run{{1.5, 2.5, -0.0}, std::make_shared<std::string>("shared"), nullptr};
    run.again = run.name;
    const auto file = file_of(run);

    save::FileReader first(file);
    const auto back = loaded(first);
    expect(back.prices == run.prices && back.name && *back.name == "shared", "the parts come back");
    expect(back.name == back.again, "an object that two parts share is one again");
    expect(file_of(back) == file, "the same file again");
    expect(first.head().inputs == 1234567 && first.head().number == 0xfedcba9876543210u, "where the run stood");

    for (std::size_t size = 0; size < file.size(); ++size)
        expect(!reason([&] { save::FileReader(file.substr(0, size)); }).empty(),
               "a file cut short after " + std::to_string(size) + " bytes is taken");
    for (std::size_t at = 0; at < file.size(); ++at) {
        for (int bit = 0; bit < 8; ++bit) {
            auto turned = file;
            turned[at] = static_cast<char>(turned[at] ^ (1 << bit));
            expect(!reason([&] { save::FileReader{turned}; }).empty(),
                   "a file with another bit in byte " + std::to_string(at) + " is taken");
        }
    }

    says(reason([&] { save::FileReader{file.substr(0, file.size() - 1)}; }), "cut short");
    says(reason([&] { save::FileReader{file + '\0'}; }), "too long");
    says(reason([] { save::FileReader{"{\"json\": true}"}; }), "not a saved state");
    auto changed = file;
    changed[save::kFileBegin.size()] = 9;
    says(reason([&] { save::FileReader{changed}; }), "version 9");
    changed = file;
    changed[file.find("the build")] = 'T';
    says(reason([&] { save::FileReader{changed}; }), "damaged in the block at byte 34");

    const save::FileReader whole(file);
    says(reason([&] { whole.require("another build", "the settings"); }), "another build");
    says(reason([&] { whole.require("the build", "other settings"); }), "other settings");

    const auto part = [&](const char* name, auto read) {
        return reason([&] {
            save::FileReader reader(file);
            reader.part(name, read);
            reader.done();
        });
    };
    std::vector<double> prices;
    says(part("name", [](save::Reader&) {}), "the part \"prices\" where \"name\" belongs");
    says(part("prices", [](save::Reader&) {}), "more than was read in its part \"prices\"");
    says(part("prices", [&](save::Reader& in) { save::read(in, prices); }), "the part \"name\" that nobody read");
    says(reason([&] {
             save::FileReader reader(file);
             for (const char* name : {"prices", "name", "again", "one more"})
                 reader.part(name, [](save::Reader& in) { in.go_on({}); });
         }),
         "no part \"one more\"");
}

// A state of more than one block goes to a disk and comes back from it.
void on_a_disk() {
    Run run{{}, std::make_shared<std::string>(100000, 'x'), nullptr};
    for (int i = 0; i < 50000; ++i) run.prices.push_back(i / 8.0);

    std::string disk, failure;
    std::size_t room = 1000000, most = 0;
    const auto write = [&](std::uint64_t at, std::string_view bytes) -> std::string {
        if (at + bytes.size() > room) return "the disk is full";
        most = std::max(most, bytes.size());
        disk.resize(std::max(disk.size(), static_cast<std::size_t>(at) + bytes.size()));
        disk.replace(static_cast<std::size_t>(at), bytes.size(), bytes);
        return {};
    };
    const auto read = [&](std::uint64_t at, char* to, std::size_t count) {
        most = std::max(most, count);
        disk.copy(to, count, static_cast<std::size_t>(at));
        return failure;
    };
    const auto text = file_of(run);
    expect(file_of(run, write).empty() && disk == text, "a file on a disk has the same bytes");
    save::FileReader file(disk.size(), read);
    const auto back = loaded(file);
    expect(back.prices == run.prices && back.name && *back.name == *run.name, "the parts come back from a disk");
    expect(most <= save::Blocks::size + save::kAroundBlock, "more than a block at once");

    // The head has one block, and the prices come behind it.
    const auto length = [&](std::size_t at) {
        const auto word = save::Reader(std::string_view(text).substr(at)).number<std::uint32_t>();
        return (word & ~save::kLastBlock) + save::kAroundBlock;
    };
    const std::size_t first = save::kFileFront + length(save::kFileFront), size = length(first);
    const auto damaged = "damaged in the block at byte " + std::to_string(first);
    disk.replace(first, size, text, first + size, size).replace(first + size, size, text, first, size);
    says(reason([&] { save::FileReader{disk}; }), damaged);
    disk = text;
    for (std::size_t at = 0; at < disk.size(); at += 4099) {
        disk[at] = static_cast<char>(disk[at] ^ 1);
        expect(!reason([&] { save::FileReader{disk}; }).empty(), "byte " + std::to_string(at) + " of a large file");
        expect(!reason([&] { save::FileReader{text.substr(0, at)}; }).empty(), "a large file that was cut");
        disk[at] = text[at];
    }

    // What happens to the disk after the file was looked through is found, too.
    const auto between = [&](auto happens) {
        save::FileReader reader(disk.size(), read);
        happens();
        return reason([&] { loaded(reader); });
    };
    says(between([&] { disk[first + 9] = 'x'; }), damaged);
    disk = text;
    says(between([&] { failure = "the disk is broken"; }), "the disk is broken");
    says(reason([&] { save::FileReader(disk.size(), read); }), "the disk is broken");
    failure.clear();
    room = 200000;
    says(reason([&] { file_of(run, write); }), "the disk is full");
    room = 1000000;
    disk.clear();
    save::FileWriter(kHead, write).part("prices", [&](save::Writer& out) { save::write(out, run.prices); });
    says(reason([&] { save::FileReader{disk}; }), "not a saved state");
}

} // namespace

int main() {
    in_memory();
    on_a_disk();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
