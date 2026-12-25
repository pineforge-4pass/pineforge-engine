// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "batch.hpp"
#include <pineforge/memory_plan.h>

namespace pineforge::batch {
// The bar files of one run: the bars of each kind and the size of the files. A
// plan takes a number of bars in place of a file.
struct BarFiles {
    // closed_trades: as many as the caller says, or one for each bar of the chart.
    // area_bytes: the size of the scratch area, 0 for a run without one.
    enum Count {
        chart_bars, closed_trades, feed_bars, own_feed_bars, aux_bars, symbols, feeds, area_bytes, count_kinds
    };
    std::array<std::uint64_t, count_kinds> counts{};
    vector<std::uint64_t> symbol_bars; // for each other symbol, all its feeds together
    std::map<string, std::uint64_t> csv_rows; // of each CSV file
    std::uint64_t file_bytes = 0;
    std::uint64_t memory_bytes = 0; // the size of those that are memory, where the run's own files lie on a disk
    std::uint64_t mapped_bytes = 0; // the size of the binary ones, each mapped until the run is over
    std::uint64_t longest = 0; // the longest line of all CSV files
    // The run's warnings can hold a list with a row for each bar of the chart: the most that
    // such a row takes in work files, and its text in the report.
    std::uint64_t warning_work = 0, warning_text = 0;
    // The most that waiting orders, open lots and their exits take in work files at one moment, and
    // in the report the lots that are open at its end, both above their room in the small files.
    std::uint64_t live_work = 0, live_report = 0;
    std::uint64_t trade_work;   // each closed trade in work files, with its names
    bool has_sink;              // the engine publishes the rows of closed trades while the run goes on
    bool rows_returned = false; // and gives them back then
    bool makes_no_file; // for the lists of its report, so that list stays with the engine
    // sizes: reads no CSV file, so that only file_bytes is right.
    BarFiles(const Options& o, const Inputs& in, bool sizes = false);
    // What the engine names for the files of the run.
    void add_plan(const pf_memory_plan_v1& plan);
    // For each bar of the chart, with so many recorded series.
    std::uint64_t chart_work(std::uint64_t series) const;
    std::uint64_t chart_report(std::uint64_t series) const;
    // The most that the work files of the run take, with so many recorded series, and its report.
    std::uint64_t work_bytes(std::uint64_t series) const;
    std::uint64_t report_bytes(std::uint64_t series) const;
    // The same with the small files.
    std::uint64_t work_limit(std::uint64_t series) const;
    // All room for the run's own files. The report is written when the engine's files are
    // gone, so until then they can have its room too: the program's own limit for work files.
    // Beside a list that stays with the engine both are there at once, each in its own room.
    std::uint64_t file_limit(std::uint64_t series) const;
    // The scratch area that a jailed run of these files needs.
    std::uint64_t area(std::uint64_t series) const;
    // For a run that made more closed trades than have room here; else empty.
    string trades_advice(std::int64_t made) const;
    // Whether the usual sizes of the engine's stores fit into this container whatever the script does: from
    // 2 GiB and twice the size of the bar files on. Then nobody has to count the memory of the run.
    bool leave_room(std::uint64_t container) const;
};

// Read from a handle that has the settings of the run and never runs.
struct EngineMemory {
    // This far out the engine's answer is a straight line in the chart's bars.
    static constexpr std::int64_t far = std::int64_t{1} << 30;
    // For 0, far and 2 * far chart bars, then for those of this run. Empty:
    // this library cannot count its memory.
    vector<pf_memory_plan_v1> plans;
    std::uint64_t series = 0; // recorded output columns
    std::uint64_t text = 0;   // bytes of its settings and output lists
};

// The memory one process needs for one run, part by part. Every part is an
// upper number in bytes: a fixed one, and so many for each thing that is
// counted. Of a bar file only the number of its rows is used, and its size for a
// container whose files lie in memory. The work files of a jailed run lie in its
// scratch area, which is memory too and counts whole.
class ProcessMemory : BarFiles {
    enum Name { program, bars, reading, engine, arena, outputs, report, part_names };
    struct Part {
        std::uint64_t fixed = 0;
        std::array<std::uint64_t, count_kinds> each{};
    };
    std::array<Part, part_names> parts_;
    std::uint64_t smallest_stores_ = 0, series_ = 0;
    std::uint64_t former_data_limit_ = 0; // of the system, before hold()
    std::optional<std::uint64_t> limit_, store_limit_, made_area_, container_limit_;
    std::uint64_t named_files_;           // the library and the generated source
    // For a container whose files lie in memory: with room for all closed trades that are counted,
    // with room for none, what each of them adds, and the size below which nothing starts.
    std::uint64_t usual_container_ = 0, bare_container_ = 0, trade_container_ = 0, refused_below_ = 0;
    // For this run, whose files may lie on a disk: the size to order, and what neither the program nor
    // the run's own files get of a container.
    std::uint64_t wanted_container_ = 0, taken_ = 0;
    // From the memory of a container. A report channel keeps a copy of the report there.
    std::uint64_t smallest_container_ = 0, file_share_ = 0, channel_share_ = 0, named_area_ = 0;
    std::optional<pf_memory_plan_v1> plan_;
    std::uint32_t open_ = 0;
    bool limited_, contained_, recorded_, channel_, jailed_, in_memory_, on_disk_;
    bool moves_; // what has no room under the limit goes to files, and the caller has set no number for them
    bool keeps_text_, held_ = false;
    bool capped_ = false; // in its container a smaller number of the caller holds the program

    std::uint64_t counted(const Part& part) const;
    std::uint64_t counted() const;     // what grows with the counts, in all parts
    std::uint64_t fixed() const;       // what does not, with its spare
    std::uint64_t others() const;      // every part but the engine's stores
    std::uint64_t spare() const;
    std::uint64_t store_share() const;
    std::uint64_t container_share() const;
    std::uint64_t files() const;       // the bar files, and the work files and the report outside the process
    std::uint64_t trade_files() const; // what a closed trade adds to them
    // The number for a container that starts this run, with the files that lie in its memory.
    std::uint64_t container(std::uint64_t in_memory) const;
    void count_containers();
    void share_container();
    // The size from which on all that is counted has room in memory, with the smallest stores.
    std::uint64_t minimum() const;
    // Below this size no run starts: the program, its bars and a room to work in. What finds no
    // room there goes to a disk, so nobody is refused for what a run could need at the worst.
    std::uint64_t floor() const;
    string floor_parts() const;
    std::uint64_t limit() const { return limit_.value_or(number()); }
    // Not for a container whose memory nobody knows, nor without the engine's part.
    bool knows_limit() const { return limited_ && (limit_ || !contained_); }
    string parts(std::uint64_t stores) const;
    string open_places() const;
    string advice() const;
    // What has room in a container of the size to order. The second one says it for a run that has
    // ended in a smaller container.
    string enough() const;
    string larger() const;
    // told: the engine's own words. Its sentence about names that found no room comes first.
    string exhausted(const string& told = {}) const;
public:
    // Make it with the library loaded and before the first bar is read.
    ProcessMemory(const Options& o, const Inputs& in, const BarFiles& bar_files);
    std::int64_t chart_rows() const { return static_cast<std::int64_t>(counts[chart_bars]); }
    void add(const EngineMemory& asked);
    // The one number for this run: the same for the same files, settings and script.
    std::uint64_t number() const;
    Value document() const;
    // Puts the numbers of this run into the line of the memory record. `held`: the limit of its container.
    void note(std::optional<std::uint64_t> held = {}) const;

    // Refuses a limit, or a container, below the smallest one for this run.
    void admit() const;
    // What a container leaves to the files of the run.
    std::uint64_t file_share() const { return file_share_; }
    // What the limit leaves to the engine's stores.
    std::uint64_t stores() const;
    // From here on the system refuses this process what lies above the limit.
    void hold(int output);
    bool held() const { return held_; }
    // Gives back the reserve that hold() kept, and tells what happened.
    Failure failure(const string& told) const;
    // For a run whose scratch area was too small.
    string area_advice() const;
    // The sentence about the limit for work files, for a run that has it from its container.
    string share_advice(string told) const;
    // Tells the program that watches the run how much of the container its copy of the report may
    // take, and the size of that container for its own sentence. Before the first byte of a report.
    void tell_channel(int fd) const;
};

// The memory that the system gives this container, from the files under `root`. Nothing: no limit.
std::optional<std::uint64_t> container_limit(const string& root);
// Whether the memory of this run can go to files. Only then the program holds itself inside the container that
// it has found, so that no run ends for a limit that nobody has set.
bool can_stay_inside(const Options& o);
// Holds it there, and answers with the limit, unless a smaller one holds it already. `in_memory`: the bytes of
// the bar files that are memory. `mapped_bars`: those of the ones that the loader maps.
std::optional<std::uint64_t> hold_in_container(const Options& o, std::uint64_t in_memory, std::uint64_t mapped_bars);
// Whether that limit still stands. It is lifted when memory can't go to files for another reason than a
// full disk.
bool stands_in_container();
// Gives the program the rest of the container, for the words about its end.
Failure out_of_container();
// For a sentence: a container is ordered in MiB.
string in_mib(std::uint64_t bytes);
// Whether files in this folder are memory. Empty when nothing tells. `device` gets the number of what
// they lie on.
std::optional<bool> files_in_memory(const string& directory, dev_t* device = nullptr);
// The folder for the work files of this run where it is known to lie on a disk, else empty. A closed run has its
// files in its area.
string disk_folder(const Options& o);

// The memory record is one line about this process, written when all else is
// done. An empty file means that the process ended without a word.
void open_memory_record(const string& path);
void write_memory_record(std::optional<std::int64_t> trades, const char* code) noexcept;

// Freed blocks go back to the system instead of staying in the process.
void steady_allocator();
// The digest of a file that is never held as a whole.
string file_sha(const string& path);
} // namespace pineforge::batch
