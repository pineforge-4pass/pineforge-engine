// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "strategy_library.hpp"
#include "market_facts.hpp"
#include "odd_rows.hpp"
#include "sha256.hpp"
#include <pineforge/pineforge.h>
#include <pineforge/report_sink.h>
#include <pineforge/execution_observer.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <type_traits>
#include <utility>
#include <vector>

namespace pineforge::batch {
using runner::Library;
using report_sink::Sha256;
using std::string;
using std::string_view;
using std::int64_t;
using std::vector;

// Resolve even the runtime functions on the module that owns the handle.
#define PF_BATCH_API(lib, name) (lib).require<decltype(&name)>(#name)
#define PF_BATCH_OPTION(lib, name) (lib).optional<decltype(&name)>(#name)

inline void check(bool condition, const string& message) {
    if (!condition) throw std::runtime_error(message);
}
// A fixed text becomes a string only when it is needed.
inline void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
inline string env(const char* name, const char* fallback = "") {
    const auto p = std::getenv(name);
    return p ? p : fallback;
}
inline string text(const char* p) { return p ? p : ""; }
string trim(string_view s);
string lowercase(string s);
string read_file(const string& path);
string sha(string_view bytes);
string real(double value);
double round4(double value);
void write_all(int fd, string_view bytes);
bool is_file(int fd); // no pipe and no terminal: what it gets waits in memory for a disk
// Takes a text piece by piece.
using Write = std::function<void(string_view)>;

// Parallel key/value vectors keep insertion order and store array items without keys.
struct Value {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    std::string value;
    vector<std::string> keys;
    vector<Value> items;
    Value() = default;
    Value(const char* s) : kind(Kind::String), value(s) {}
    Value(std::string s) : kind(Kind::String), value(std::move(s)) {}
    Value(bool b) : kind(Kind::Bool), value(b ? "true" : "false") {}
    Value(double d) : kind(Kind::Number), value(real(d)) {}
    template<class T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
    Value(T n) : kind(Kind::Number), value(std::to_string(n)) {}
    static Value boolean(bool b) { return b; }
    static Value string(std::string s) { return s; }
    static Value number(std::string token);
    bool insert(std::string key, Value item, bool unique);
    // The same for whoever puts in key after key, as the parser does. `places` begins empty and goes from call to call:
    // it tells where the keys of a large object stand, so that none is looked for from the first one on.
    using Places = vector<std::uint32_t>;
    bool insert(std::string key, Value item, bool unique, Places& places);
    Value& operator[](const std::string& key);
    const Value& get(const std::string& key) const;
    const Value& at(const std::string& key) const;
    bool has(const std::string& key) const;
    bool null() const { return kind == Kind::Null; }
    bool yes() const { return kind == Kind::Bool && value == "true"; }
    bool integral() const { return kind == Kind::Number && value.find_first_of(".eE") == std::string::npos; }
    int64_t integer() const;
    double numeric() const;
    // A calculated number: null means it was too large for a double and reads as NaN.
    double reported() const;
    std::string dump(bool canonical = false) const;
};
// The same convention on the way out: a number that is not finite becomes null.
Value reported(double value);
Value object(std::initializer_list<std::pair<string, Value>> entries = {});
Value array(std::initializer_list<Value> entries = {});
Value parse(string_view data, bool unique = false);
struct Failure : std::runtime_error {
    string code;
    Value args;
    int status;
    Failure(string message, string name, Value fields = object(), int exit_status = 1)
        : std::runtime_error(message), code(std::move(name)), args(std::move(fields)), status(exit_status) {}
};
struct Unsupported : std::runtime_error { using std::runtime_error::runtime_error; };

// A supervised writer is owned even before parsing. An ordinary borrowed
// descriptor becomes ours only once the sink ABI has been admitted.
struct SinkWriter {
    int fd;
    explicit SinkWriter(int descriptor) : fd(descriptor) {}
    SinkWriter(const SinkWriter&) = delete;
    ~SinkWriter();
    void finish();
};
struct Options {
    string so, chart, cpp, info, index, input_tf, script_tf, zone, distribution = "endpoints";
    string market; // the name of a market profile
    string converter_warnings; // the file with what the converter warns of in the script, for the report
    string aux_feed, aux_input_tf;
    string sink, replay_path, identity, directory;
    string trade_text;            // a file of its own for the names and comments of the trades
    std::optional<bool> magnify;  // empty: not given, so the script's declaration counts
    bool weighted = false, transpiled = false, replay = false;
    bool binary = false, verify = true, bench = false;
    int samples = 4, dist = 3, warmup = 3, repeats = 20;
    int64_t feed_limit = 0;
    std::optional<int64_t> start, series_limit, lookback;
    std::optional<int64_t> array_limit, matrix_limit, map_limit; // 0: none; empty: the strategy's default
    Value inputs = object(), overrides = object();
    Value window = object();
    string inventory;
    std::optional<int64_t> inventory_limit;
    int phase_fd = -1;
    bool selected = false, validate_only = false;
    string metrics;
    bool outputs = false;
    bool jailed = false, capabilities = false, supervised = false;
    std::optional<std::uint64_t> live_limit, memory_limit, process_limit, work_limit;
    bool process_limit_auto = false, work_limit_auto = false, memory_plan = false, memory_record = false;
    // The memory of the container, which the program and its files share. Automatic and
    // without a number: the system has set no limit, which only a plan may find.
    std::optional<std::uint64_t> container_limit;
    bool container_auto = false;
    // The memory that the system has given this container. It holds the program where its memory can go to
    // files, also beside a larger limit of the caller. Elsewhere the engine's stores get sizes that fit into it.
    std::optional<std::uint64_t> found_limit;
    // The disks that hold all files of a run with one of these limits. No file there takes memory of
    // the container, so they have no share of it. Empty: some file is memory, or nothing tells.
    std::set<dev_t> disks;
    bool channel = false; // asked for beside a plan, which counts it and does not open it
    std::optional<std::uint64_t> chart_bars, aux_bars; // a plan takes them in place of a file
    std::optional<std::uint64_t> closed_trades; // that have room in the files; empty: one for each bar
    std::optional<std::uint64_t> area; // the size of a scratch area that the caller has made
    bool in_memory = false; // the work files, which are in no folder then
    bool rows_out = false; // the rows of the report go to a descriptor of the caller
    bool blocks = false;   // the sink gets a result file, whose rows nobody here reads again
    int sink_fd = -1, output = -1;
    int share_fd = -1; // the program that watches a report channel reads its share of the container here
    std::shared_ptr<SinkWriter> private_writer;
    string totals, finer_feed, finer_input_tf, magnifier_chart;
    bool contained() const { return container_auto || container_limit; }
    bool process_limited() const { return process_limit_auto || process_limit; }
    bool limited() const { return process_limited() || contained(); }
    bool counted() const { return memory_plan || memory_record || limited(); }
    // It runs more than once, or the engine keeps rows that have no number.
    bool uncountable() const { return bench || replay || !metrics.empty() || !trade_text.empty(); }
    bool work_limited() const { return work_limit_auto || work_limit; }
    // A jailed run writes no file, so the text of its report waits in memory.
    bool keeps_text() const { return jailed && !rows_out; }
};
// The folder of a run whose work files are in memory. Each is there under its number while it is open.
// No other file can be made there, so a strategy library that does not know the setting fails and
// writes nothing to a disk.
constexpr auto open_files = "/proc/self/fd";
// The engine reads its limit for work files here, always as a plain number.
constexpr auto work_limit_variable = "PINEFORGE_WORK_FILE_LIMIT_BYTES";
// The same limit for the files of this program. What is open at the first call is the caller's.
void limit_own_files(std::uint64_t bytes);
// Under that limit too: a report that goes into a file, with that file and all that still stands.
void admit_report(int fd, std::uint64_t bytes);
// Without a limit: what is open now is the caller's, and the bytes in use of all other files that stand
// later, those of the engine and those of this program.
void note_open_files();
std::uint64_t own_files();
// Bars from a pipe can be read only once, and a run that counts them before it loads them reads them twice.
// So the count puts them into a file without a name in this folder. The file counts in the limit for work
// files, if the user has set one. False: there can be no such file, and nothing was read.
bool keep_pipe(const string& path, const string& folder, std::optional<std::uint64_t> limit);
// Where the bars of this path are to be read: there, or in the file that keeps its pipe. Throws each time where
// the file could not take all of them: the pipe has been read by then, so nobody may read on in it.
string bars_at(const string& path);
// All bars are loaded, and the disk has the room of these files back.
void drop_pipes();
// A path as Python's pathlib writes it: without redundant separators and '.' components, but with '..'.
string as_pathlib(const string& path);

class Clock {
#ifdef PINEFORGE_TEST_PROGRAM
    // A script holds tagged absolute readings, never durations or report fields.
    vector<std::pair<string, string>> readings_;
    std::size_t cursor_ = 0;
    string next(const char* tag);
public:
    Clock();
    void finish() const;
#else
public:
    void finish() const {}
#endif
    double wall();
    double monotonic();
    int64_t counter();
};

struct Bars {
    // A mapped file, or the one array a CSV was read into.
    std::shared_ptr<void> rows, closes;
    string digest, raw_digest;
    int count = 0;
    std::size_t offset = 0;
    OddRows odd;  // what stands out in its rows
    int misfit = 0;  // the first of the exchange's own bars, from 1 on, whose close doesn't fit (validate_feed)
#ifdef PINEFORGE_TEST_PROGRAM
    std::uint64_t looked = 0;  // how many of its rows were looked at one by one behind the library's reader
#endif
    bool binary = false;
    pf_bar_t* data() {
        auto* p = static_cast<pf_bar_t*>(rows.get());
        return offset ? p + offset : p;
    }
    const pf_bar_t* data() const {
        auto* p = static_cast<const pf_bar_t*>(rows.get());
        return offset ? p + offset : p;
    }
    const int64_t* ends() const { return static_cast<const int64_t*>(closes.get()); }
};
// Several columns of a CSV file can answer to one name. The last one is read, so all have to say the same in every row.
class Twins {
    struct Name { string name; vector<std::size_t> places; };
    vector<Name> names_;
public:
    void add(string name, vector<std::size_t> places);  // all columns that answer to it
    bool empty() const { return names_.empty(); }
    // Why this row is refused, to stand behind the file's name. Empty: it isn't.
    string part(const vector<string_view>& row, int64_t line) const;
};
// Named columns of a CSV file, one value for each row. An empty cell is an absent value, NaN.
struct Columns {
    string where, time;  // how a refusal begins; the column with the times, if one is read
    vector<string> names;
    vector<int64_t> times;
    vector<vector<double>> values;
    vector<std::size_t> places;
    Twins twins;
    void find(const vector<string_view>& header, std::size_t rows);
    void add(const vector<string_view>& row, int64_t line);
};
struct Feed { string frame; Bars bars; std::unique_ptr<Columns> extras; };
struct Recorded { string key; Columns rows; string raw_digest; };
struct Instrument { string key; Value facts; vector<Feed> feeds; };
struct FeedInputError : std::runtime_error {
    const char* reason;
    FeedInputError(const string& message, const char* why) : std::runtime_error(message), reason(why) {}
};
struct Inputs {
    Bars chart;
    Bars aux_security;
    Value info, feed_record, own_feed_record, index;
    Value market; // for the report: the market profile and what the user has set over it, else null
    runner::SisterProfile sister; // of that profile
    vector<Instrument> instruments;
    vector<Feed> own_feeds;
    Value window;
    Bars aux_security_finer;
    vector<Recorded> recorded;
    Bars magnifier_chart;
    Value ignored_names; // For the report: what note_ignored_names has said, or null.
    vector<string> notes; // for the report and the screen: what stands out in the files beside the chart
    vector<Value> warnings; // the same with a code, as the engine's own warnings
    std::map<string, std::uint64_t> csv_rows; // of each CSV file, once they are counted
    std::size_t rows_of(const string& path) const {
        const auto at = csv_rows.find(path);
        return at == csv_rows.end() ? 0 : static_cast<std::size_t>(at->second);
    }
    // For the head of a result file: where the run comes from, and the sum of its generated source.
    string origin;
    Value script;
};
// expected: the rows of a CSV file if they are counted, else 0. The array for the bars gets that much room.
// frame: the timeframe of a feed with close times. told: that of a chart, or of a feed without them, as the run was
// told, to see whether the file has seconds in the place of milliseconds. own: the feed is one of the exchange's own
// for the chart, and a run doesn't ask when its bars close.
Bars load_bars(const string& path, bool binary, bool verify, std::size_t expected,
               const string& frame = {}, bool raw_hash = false, Columns* extras = nullptr, const string& told = {},
               bool own = false);
// Whether each bar of another symbol has the close that it gets where its file gives none.
bool lasts_as_its_frame(const Bars& bars, const string& frame);
Bars load_aux_security_bars(const string& path, std::size_t expected, const string& told, bool finer = false);
Bars load_magnifier_chart(const string& path, std::size_t expected);
// Whose prices a file holds: the chart's, those of the exchange's own days, or another symbol's.
enum class Whose { Chart, OwnDays, Another };
// What the odd rows of a file mean: a refusal, or words for the report, one for each kind. `name` is what these words
// call the file, and `at_zero` whether the symbol's facts say that it trades at 0.
vector<string> judge_rows(const Bars& bars, Whose whose, const string& path, const string& name, bool at_zero);
Recorded load_recorded(const string& key, const string& path, std::size_t expected);
string bar_digest(const Bars& bars, bool auxiliary);
string timeframe(string frame);
int convert(int argc, char** argv);
#ifdef PINEFORGE_TEST_PROGRAM
// A trace for a test: the rows that the engine is given, and single lines.
void handoff(const Bars& bars, bool auxiliary);
void diagnostic(const string& message);
#else
inline void handoff(const Bars&, bool) {}
#endif
void resolve_chart(Options&, Inputs&);
void judge_chart(const Options&, Inputs&);  // refuses it for a row that no chart can have
void load_feeds(const Options&, Inputs&);
void load_info(const Options&, Inputs&);
// What the symbol's record says about its days, for the plan of a range: each list as
// install_feeds() sends it to the run. The hours stay texts of the record.
struct MarketDays {
    string type;
    vector<std::int32_t> holidays;
    vector<pf_session_correction_v1> corrections;
    vector<int64_t> trading_days; // opening and exclusive close, day by day
    bool listed() const { return !holidays.empty() || !corrections.empty() || !trading_days.empty(); }
};
MarketDays market_days(const Value& info);
Value install_feeds(const Library&, pf_strategy_t, const Inputs&);
void note_ignored_names(Inputs&);

// Disk-backed columns allow validation, replay joins and native cleanup before
// the first report byte is committed, without retaining the curve in a DOM.
class Column {
public:
    // Hands every row to its argument.
    using Reading = std::function<void(const Write&)>;
private:
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, &std::fclose};
    // Without a file. A full piece stays where it is, so the text is there once.
    vector<string> pieces_;
    // Or the rows stay with the engine. They are only counted here, and read again at the end.
    Reading again_;
    std::uint64_t bytes_ = 0; // of these rows, and of those in a file
    std::uint64_t uncounted_ = 0; // of the last ones in a file: not told yet to the count of waiting pages
public:
    static constexpr std::size_t piece_bytes = 16 * 1024;
    std::size_t size = 0;
    explicit Column(const string& directory);
    explicit Column(Reading again) : again_(std::move(again)) {}
    bool needs_run() const { return bool(again_); }
    void append(string_view row);
    void append_rows(string_view rows, std::size_t count); // each with a comma behind it
    void rewind();
    Value read();
    void publish(const Write& write); // all rows, each time
    std::uint64_t published() const;  // the bytes of that
};
struct Report {
    string start, middle, end;
    // The lists of the run warnings stand in the start, each where a line feed holds its place.
    vector<Column> warnings;
    Column trades, equity;
    // The lists of the recorded outputs come behind the end, each with the text after it.
    vector<std::pair<Column, string>> lists;
    std::optional<int64_t> closed; // trades, those still open only where the engine's totals count them
    Value sink; // what it says about its result file, whose last block says the same
    // The bars, the library and the run, for a list whose rows are still with the engine. The
    // last one is freed first.
    std::array<std::shared_ptr<void>, 3> run;
    explicit Report(const string& dir) : trades(dir), equity(dir) {}
    string& tail() { return lists.empty() ? end : lists.back().second; }
    void publish(const Write& write); // the same text each time
    std::uint64_t bytes() const;      // of that text
};
struct Capture {
    string primary, companion;
    std::shared_ptr<SinkWriter> writer;
    bool own_primary = false, own_companion = false; // a file of ours that still has its name
    std::array<int, 2> nameless{{-1, -1}};           // those two without one, as long as they are open
    std::unique_ptr<SinkWriter> totals;              // the engine writes to it until the strategy is freed
    Capture() = default;
    Capture(const Capture&) = delete;
    ~Capture();
    void configure(const Options&, const Library&, pf_strategy_t, bool body, const string& origin);
    void check_totals(const pf_report_t&) const;
    // Adds the report and the last block to a result file, and lets go of it.
    void finish(Report& report);
};
void check_engine_status(const Library&, pf_strategy_t, const Failure* fallback = nullptr);
struct Wire {
    Value header, trailer;
    std::array<int64_t, 256> counts{};
};
// Takes whole lines off the front of a text as they stand, counts their rows and returns their bytes.
using TakeLines = std::function<std::size_t(string_view, std::array<int64_t, 256>&)>;
// Only the lines that take leaves are parsed. The line number of a failure is right without it.
Wire scan(const string& path, const string& schema, const string& identity,
          const std::function<void(char, Value&&)>& consume, const TakeLines& take = {});
struct Replay {
    Column trades, equity;
    Value scalars;
    string binding;
    explicit Replay(const string& dir) : trades(dir), equity(dir) {}
    void verify(const string&, const Options&, const Library&, pf_strategy_t);
    void compare(const Library&, pf_strategy_t) const; // the scalars with those of the engine
    void join_trade(Value& trade, std::size_t index);
    void join_equity(Value& point, std::size_t index);
};
// The replay's file beside the report's, in one pass over both: with each row the library takes one of its
// lines. Here a fault only throws. Replay::verify has the words for it and starts from the beginning.
class ReplayLines {
    std::ifstream stream_;
    Sha256 hash_;
    string text_; // of whole lines and the start of one; those up to used_ are taken
    std::size_t used_ = 0, trades_ = 0, points_ = 0;
    bool read();
public:
    ReplayLines(const string& path, const string& identity);
    void give(pf_report_rows_v1& rows);
    void taken(const pf_report_rows_v1& rows);
    void finish(Replay& replay, const Library&, pf_strategy_t); // behind the last row
};
class Outputs;
struct Rows {
    Report& report;
    Replay* replay;
    Outputs* outputs;
    Value reference;
    // A native run can have the engine's totals count a trade that is still open. Then these count it, too.
    bool open_counts = false;
    int64_t closed = 0, wins = 0, losses = 0;
    double best = 0, worst = 0, cumulative = 0, peak = 0, drawdown = 0;
    bool early = false;
    bool external = false;
    pf_equity_point_t first{}, last{};
    Rows(Report& result, Replay* companion, Outputs* recorded)
        : report(result), replay(companion), outputs(recorded) {}
    void trade(Value row);
    void point(Value row);
    void sums(const pf_report_sink_summary_v1&, const pf_report_sink_diagnostics_v1&);
    bool take_lines(const Capture&, const Options&, const Library&, pf_strategy_t, Wire&);
    void load(const Capture&, const Options&, const Library&, pf_strategy_t, const pf_report_t&);
    Value summary(const pf_report_t&) const;
};
struct Run {
    const Library& lib;
    pf_strategy_t state = nullptr;
    pf_report_t report{};
    Capture capture;
    Value info, settings;
    std::optional<std::pair<int64_t,int64_t>> extent;
    explicit Run(const Library& library) : lib(library) {}
    Run(const Run&) = delete;
    ~Run();
    void release();
    void check_status() const;
};
// Writes the file of --trade-text, once the run is over.
void write_trade_text(const Options&, const Run&);
// What a run recorded. Every value goes into the column of its list as soon as
// its row is read. The manifest, the constants and the horizontal lines stay in
// memory: they do not grow with the run.
class Outputs {
    struct Series { Value entry; int64_t slot; Column values; };
    const Run& run_;
    const bool lists_; // no: the rows are in a sink of the caller
    const string directory_;
    Value document_, record_, constants_ = array(), lines_ = array();
    int64_t rows_ = 0;
    Column opens_, closes_, events_;
    vector<Series> series_; // in slot order
    std::exception_ptr fault_; // of a list, told after the checks of the sink
    void event(const Value& row);
public:
    Outputs(const Run&, const string& directory, bool lists);
    // Takes the rows, events and constants of the sink and leaves other rows alone.
    void read(char tag, Value&& row);
    // Or many rows at once: the lists that the library fills from their lines, with a place for each,
    // and then what it has put there.
    vector<pf_report_list_v1> lists(string& places) const;
    void take(const vector<pf_report_list_v1>& lists, std::uint64_t rows);
    bool whole() const { return !fault_; }
    void restart(); // as before the first row, if it was whole then
    // Every check that can still refuse the run.
    void finish();
    void write(Report& report);
};

struct Phases {
    Clock& clock;
    int fd;
    bool enabled;
    std::array<double, 5> times{};
    unsigned entered = 0;
    std::exception_ptr failure;
    Phases(Clock& clock, const Options& o);
    unsigned advance(unsigned phase);
    Value timing() const;
    static int boundary(void*, const pf_execution_boundary_v1*, pf_boundary_receipt_v1*) noexcept;
};
struct Window {
    static bool available();
    int64_t start = 0, end = 0, fed_start = 0, preroll = 0, seconds = 0;
    string primary;
    pf_selected_plan_result_v1 plan{};
    explicit Window(const Options&);
    void prepare(const Options&, Inputs&);
    void verify(const Run&) const;
};
Value report_shape(std::size_t points, std::size_t trades);
void check_window(const Value&, const Value&, const Value&, const Rows&);
Value fingerprint(const Options&, const Inputs&, const Run&, const Value& runtime);
// The script and the bars as the fingerprint names them, before the run begins.
void set_origin(const Options&, Inputs&);
Report assemble(const Options&, const Inputs&, const Run&, double elapsed, const Value& samples, Phases&);
Report execute(Options&, Clock&, Phases&, Window&);
} // namespace pineforge::batch
