// SPDX-License-Identifier: Apache-2.0
#include "batch_memory.hpp"
#include "market_facts.hpp"
#include <pineforge/detail/waiting_pages.hpp>
#include <pineforge/detail/work_files.hpp>
#include <pineforge/timeframe.hpp>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fcntl.h>
#include <sstream>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/vfs.h>
#endif

namespace pineforge::batch {
void write_all(int fd, string_view bytes) {
    while (!bytes.empty()) {
        const auto written = ::write(fd, bytes.data(), bytes.size());
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) throw std::runtime_error("short report write");
        bytes.remove_prefix(static_cast<std::size_t>(written));
    }
}
bool is_file(int fd) {
    struct stat info{};
    return !::fstat(fd, &info) && S_ISREG(info.st_mode);
}
#ifdef PINEFORGE_TEST_PROGRAM
void diagnostic(const string& message) {
    if (const auto fd = std::getenv("PF_BATCH_DIAGNOSTIC_FD"))
        write_all(std::stoi(fd), message + "\n");
}
#ifdef __linux__
// A test hears which files this program sends to a disk. Nothing in it takes memory, which can be used up.
static int tell_sent(int fd, int result) {
    const int error = errno;
    const char* const out = std::getenv("PF_BATCH_DIAGNOSTIC_FD");
    char link[32], text[4096] = "to the disk ";
    const auto head = std::strlen(text);
    std::snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const auto name = out ? ::readlink(link, text + head, sizeof text - head - 1) : -1;
    if (name > 0) {
        const auto size = head + static_cast<std::size_t>(name);
        text[size] = '\n';
        if (::write(std::atoi(out), text, size + 1) < 0) std::abort();
    }
    errno = error;
    return result;
}
extern "C" int __real_fdatasync(int);
extern "C" int __real_sync_file_range(int, off64_t, off64_t, unsigned);
extern "C" int __wrap_fdatasync(int fd) { return tell_sent(fd, __real_fdatasync(fd)); }
extern "C" int __wrap_sync_file_range(int fd, off64_t from, off64_t size, unsigned how) {
    return tell_sent(fd, __real_sync_file_range(fd, from, size, how));
}
// It also brings the files in which a system shows a container.
static void take_test_container() {
    using pineforge::detail::WaitingPages;
    const auto group = std::getenv("PF_BATCH_TEST_GROUP");
    if (!group) return;
    static WaitingPages pages(group);
    WaitingPages::of_container() = pages.limited() ? &pages : nullptr;
}
#endif

Clock::Clock() {
    const auto script = std::getenv("PF_BATCH_CLOCK");
    if (!script) return;
    std::istringstream stream(script);
    string tag, value;
    while (stream >> tag) {
        check(bool(stream >> value), "missing clock value");
        readings_.emplace_back(tag, value);
    }
    check(!readings_.empty(), "empty clock script");
}
string Clock::next(const char* tag) {
    check(cursor_ < readings_.size() && readings_[cursor_].first == tag, "clock sequence mismatch");
    const auto& reading = readings_[cursor_++];
    diagnostic("clock " + reading.first + " " + reading.second);
    return reading.second;
}
void Clock::finish() const { check(cursor_ == readings_.size(), "unused clock readings"); }
#endif
double Clock::wall() {
#ifdef PINEFORGE_TEST_PROGRAM
    if (!readings_.empty()) return std::stod(next("wall"));
#endif
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}
double Clock::monotonic() {
#ifdef PINEFORGE_TEST_PROGRAM
    if (!readings_.empty()) return std::stod(next("phase"));
#endif
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int64_t Clock::counter() {
#ifdef PINEFORGE_TEST_PROGRAM
    if (!readings_.empty()) return std::stoll(next("counter"));
#endif
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

namespace {
bool truth(const string& raw) {
    const auto s = lowercase(trim(raw));
    return s == "true" || s == "1" || s == "on" || s == "yes";
}
Value pairs(const string& s, const string& option) {
    if (trim(s).empty()) return object();
    Value doc = parse(s);
    const string label = "--" + option;
    if (doc.kind != Value::Kind::Object)
        throw Failure("error: " + label + " must be a JSON object", "run_request_invalid",
                      object({{"option", option}}));
    for (std::size_t i = 0; i < doc.items.size(); ++i) {
        auto& v = doc.items[i];
        if (v.kind == Value::Kind::Number) v = Value(v.value);
        if (v.kind != Value::Kind::String) {
            const auto kind = v.null() ? "null" : v.kind == Value::Kind::Bool ? "boolean" :
                              v.kind == Value::Kind::Array ? "array" : "object";
            throw Failure("error: " + label + ": " + Value(doc.keys[i]).dump() +
                          " must be a string or a number, got " + kind,
                          "run_request_invalid", object({{"option", option}}));
        }
    }
    return doc;
}
string scratch() {
    for (const string& dir : {env("TMPDIR", "/tmp"), string("/var/tmp")}) {
        if (::access(dir.c_str(), W_OK | X_OK)) continue;
#ifdef __linux__
        struct statfs fs{};
        if (::statfs(dir.c_str(), &fs) || fs.f_type == 0x01021994 || fs.f_type == 0x858458f6)
            continue;
#endif
        return std::filesystem::absolute(dir).string();
    }
    throw Failure("no disk directory for report sink", "run_request_invalid",
                  object({{"option", "spill_dir"}}));
}

[[noreturn]] void invalid_request(const string& message, int status = 1) {
    throw Failure(message,"run_request_invalid",object({{"option","arguments"}}),status);
}
// It stood for three limits at once, which have options of their own.
[[noreturn]] void tv_compat_gone(const string& name) {
    invalid_request("error: " + name + " is gone; give --max-symbol-feeds 256, --max-inventory-bytes 8388608 "
                    "and --limit-ta-lookback 15000 in its place", 2);
}
int64_t integer(const string& option, string_view s, bool nonnegative = true) {
    // from_chars accepts a minus sign but needs us to handle a single leading plus.
    if (s.size() > 1 && s.front() == '+' && s[1] >= '0' && s[1] <= '9') s.remove_prefix(1);
    int64_t n{};
    const auto end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data(), end, n);
    if (parsed.ec != std::errc{} || parsed.ptr != end || (nonnegative && n < 0))
        invalid_request("error: " + option + (nonnegative ? " requires a nonnegative decimal integer"
                                                         : " requires a decimal integer"), 2);
    return n;
}
std::optional<int64_t> env_limit(const char* name) {
    if (const auto value = std::getenv(name)) return integer(name, value);
    return std::nullopt;
}
// Digits only.
std::uint64_t whole(const string& option, string_view s, const string& unit, std::uint64_t most) {
    std::uint64_t n{};
    const auto end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data(), end, n);
    if (parsed.ec != std::errc{} || parsed.ptr != end || n > most)
        invalid_request("error: " + option + " requires " + unit + " up to " + std::to_string(most), 2);
    return n;
}
std::uint64_t memory_bytes(const string& option, string_view s) {
    return whole(option, s, "a whole number of bytes", UINT64_MAX);
}
std::uint64_t trade_count(const string& option, string_view s) {
    return whole(option, s, "a whole number of closed trades", INT32_MAX);
}
// A limit in bytes, or the word for the number that the program works out itself.
void set_limit(const string& option, string_view s, std::optional<std::uint64_t>& bytes, bool& automatic) {
    bytes.reset();
    automatic = s == "auto";
    if (!automatic) bytes = whole(option, s, "auto or a whole number of bytes", UINT64_MAX);
}
// Digits only, like the memory limit. A count below the smallest is raised to it.
int run_count(const string& option, string_view s, int smallest) {
    std::uint32_t n{};
    const auto end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data(), end, n);
    if (parsed.ec != std::errc{} || parsed.ptr != end || n > INT32_MAX) {
        string field = option.substr(2);
        std::replace(field.begin(), field.end(), '-', '_');
        throw Failure("error: " + option + " requires a whole number up to 2147483647",
                      "run_request_invalid", object({{"option", field}}), 2);
    }
    return std::max(smallest, static_cast<int>(n));
}
bool aliases(int left, int right) {
    struct stat a{}, b{};
    return left == right || (!::fstat(left,&a) && !::fstat(right,&b) &&
                            a.st_dev == b.st_dev && a.st_ino == b.st_ino);
}
constexpr auto container_option = "--container-memory-limit";
constexpr auto container_name = "PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES";
constexpr auto trades_option = "--closed-trades";
constexpr auto memory_record_option = "--memory-record";
constexpr auto memory_record_variable = "PINEFORGE_MEMORY_RECORD";
constexpr auto files_option = "--work-files";
constexpr auto files_variable = "PINEFORGE_WORK_FILES";
// For an option that counts before the others are read. The flag wins, the last one if there
// are several.
std::optional<string> early_option(int argc, char** argv, const char* option, const char* variable) {
    std::optional<string> given;
    if (const auto value = std::getenv(variable)) given = value;
    const string assigned = string(option) + "=";
    for (int i = 1; i < argc; ++i) {
        const string token = argv[i];
        if (token == option && i+1 < argc) given = argv[++i];
        else if (token.compare(0, assigned.size(), assigned) == 0) given = token.substr(assigned.size());
    }
    return given;
}
// The record also tells of an option that is refused.
void start_memory_record(int argc, char** argv) {
    if (const auto path = early_option(argc, argv, memory_record_option, memory_record_variable))
        open_memory_record(*path);
}
// The strategy library, and the program that watches a report channel, read the variable.
bool place_work_files(int argc, char** argv) {
    const auto place = early_option(argc, argv, files_option, files_variable);
    return !place || !::setenv(files_variable, place->c_str(), 1);
}
bool says_memory(string_view place) {
    if (place != "disk" && place != "memory")
        invalid_request(string("error: ") + files_option + " or " + files_variable + " requires disk or memory", 2);
    return place == "memory";
}
string memory_folder() {
    const int probe = pineforge::detail::open_memory_file();
    if (probe < 0)
        invalid_request(string("error: ") + files_option + " memory is refused by the system: " +
                        std::strerror(errno), 2);
    ::close(probe);
    return open_files;
}
int private_fd(const char* name) {
    auto s = env(name);
    int result = -1;
    auto p = std::from_chars(s.data(),s.data()+s.size(),result);
    if (s.size() > 10 || p.ec != std::errc{} || p.ptr != s.data()+s.size() ||
        result < 3 || result == 5) return -1;
    return result;
}

const std::set<string_view> controls = {
    "--report-channel","--terminal-status-fd","--report-max-bytes","--diagnostic-max-bytes",
    "--channel-wall-ms","--channel-stall-ms","--post-exit-drain-ms","--stop-grace-ms",
    "--planned-sink-bytes","--attempt-id","--host-attestation-fd"};
// Whether one of these options is on the command line.
bool has_option(int argc, char** argv, const std::set<string_view>& options) {
    for (int i = 1; i < argc; ++i) {
        string_view arg(argv[i]);
        if (arg == "--") break;
        if (options.count(arg.substr(0,arg.find('=')))) return true;
    }
    return false;
}
bool channel_requested(int argc, char** argv) {
    for (auto name : {"PINEFORGE_REPORT_CHANNEL","PINEFORGE_TERMINAL_STATUS_FD",
                      "PINEFORGE_REPORT_MAX_BYTES","PINEFORGE_DIAGNOSTIC_MAX_BYTES","PINEFORGE_CHANNEL_WALL_MS",
                      "PINEFORGE_CHANNEL_STALL_MS","PINEFORGE_CHANNEL_POST_EXIT_DRAIN_MS","PINEFORGE_CHANNEL_STOP_GRACE_MS",
                      "PINEFORGE_REPORT_PLANNED_SINK_BYTES","PINEFORGE_REPORT_ATTEMPT_ID","PINEFORGE_REPORT_HOST_ATTESTATION_FD"})
        if (std::getenv(name)) return true;
    return has_option(argc,argv,controls);
}
// The public channel belongs to the installed supervisor. Its child is this
// same executable with private writers, never a second backtest implementation.
// A memory plan counts the supervisor and starts none.
int dispatch_channel(int argc, char** argv) {
    if (!channel_requested(argc,argv) || has_option(argc,argv,{"--memory-plan"})) return -1;
    namespace fs = std::filesystem;
    std::error_code ec;
    auto self = fs::read_symlink("/proc/self/exe",ec);
    if (ec) self = fs::absolute(argv[0]);
    vector<string> command{"python3","-B",(self.parent_path()/"pineforge_report_supervise.py").string()};
#ifdef PINEFORGE_TEST_PROGRAM
    // A test starts the supervisor through a script of its own.
    if (const auto start = std::getenv("PF_BATCH_TEST_SUPERVISOR")) command.insert(command.begin()+2,start);
#endif
    vector<string> producer{"--",self.string()};
    for (int i = 1; i < argc; ++i) {
        const string_view arg(argv[i]);
        if (arg == "--") {
            for (; i < argc; ++i) producer.emplace_back(argv[i]);
            break;
        }
        const auto eq = arg.find('=');
        const auto key = arg.substr(0,eq);
        if (controls.count(key) || key == "--report-sink" || key == "--report-sink-fd" || key == "--run-phase-fd") {
            command.emplace_back(arg);
            if (eq == arg.npos) command.emplace_back(++i < argc ? argv[i] : "");
        } else producer.emplace_back(arg);
    }
    vector<char*> args;
    for (auto& token : command) args.push_back(token.data());
    for (auto& token : producer) args.push_back(token.data());
    args.push_back(nullptr);
    ::execvp(args.front(),args.data());
    std::perror("pineforge-run: cannot start report supervisor");
    return 1;
}
// The memory that the system gives this container.
std::optional<std::uint64_t> system_limit() {
#ifdef PINEFORGE_TEST_PROGRAM
    // A test brings a file of its own.
    return container_limit(env("PF_BATCH_TEST_GROUP", "/sys/fs/cgroup"));
#else
    return container_limit("/sys/fs/cgroup");
#endif
}
// Whether this is no run that a container could hold: it starts none, or its files lie in an area or in a
// quota of the host.
bool takes_no_container(const Options& o) {
    return o.memory_plan || o.jailed || o.capabilities || o.validate_only || std::getenv("PF_SCRATCH_ARENA_FD") ||
        env("PF_RUN_QUOTA_MODE") == "managed";
}
// The same memory for a run that a container could hold. A size that the machine doesn't have is no limit.
std::optional<std::uint64_t> found_limit(const Options& o) {
    if (takes_no_container(o)) return std::nullopt;
    const auto pages = static_cast<std::uint64_t>(::sysconf(_SC_PHYS_PAGES));
    const auto size = system_limit();
    return size && *size / static_cast<std::uint64_t>(::getpagesize()) < pages ? size : std::nullopt;
}
// Where the files of a run are memory, a limit for the program alone doesn't hold them. The run goes on,
// and one line says so. A container that the system has limited would end it without a word. So there the
// container holds both, as if the caller had named it, and the caller's number stays the most that the
// program gets. A run without a limit only gets a line about its container.
void look_at_files(Options& o) {
    if (o.contained() || !o.disks.empty() || o.work_limit || o.uncountable() || takes_no_container(o)) return;
    const auto size = o.process_limited() ? o.found_limit : system_limit();
    if (!o.process_limited() && !size) return;
    auto place = string("with ") + files_option + " memory";
    if (!o.in_memory) {
        string folder = o.directory;
        if (folder.empty()) {
            // The engine takes the same one by itself, and says so when there is none.
            try { folder = scratch(); } catch (const Failure&) { return; }
        }
        if (!files_in_memory(folder).value_or(false)) return;
        place = "in " + folder;
    }
    if (!o.process_limited()) {
        std::fprintf(stderr, "pineforge-run: the container has %s, and the files of this run count in it, because "
                     "they are memory too; %s auto, or %s=auto, keeps the run and its files inside\n",
                     in_mib(*size).c_str(), container_option, container_name);
        return;
    }
    if (size) {
        o.container_limit = size;
        // The files have a limit now, so nobody compares them with their plan.
        o.work_limit_auto = false;
        ::unsetenv(work_limit_variable);
    }
    const auto holds = size ? "its container of " + in_mib(*size) + " holds both"
                            : string("they come on top of it; ") + container_option + " in its place holds both";
    std::fprintf(stderr, "pineforge-run: --process-memory-limit holds the program alone, and %s the files of this "
                 "run are memory too, so %s\n", place.c_str(), holds.c_str());
}
// Where the program that watches a report channel keeps its copy: the first of these folders that
// Python can write to.
string channel_folder() {
    for (const string& folder : {env("TMPDIR"), env("TEMP"), env("TMP"), string("/tmp"), string("/var/tmp")})
        if (!folder.empty() && !::access(folder.c_str(), W_OK | X_OK)) return folder;
    return ".";
}
// The disks that hold every file of a run with a memory limit. No file there takes memory of its
// container. None of them when one file is memory, or when nothing tells and the user has not said that
// it is a disk either: then all files count in the container.
std::set<dev_t> disks_of(const Options& o) {
    namespace fs = std::filesystem;
    if (o.jailed || o.in_memory || std::getenv("PF_SCRATCH_ARENA_FD")) return {};
    const bool said = env(files_variable) == "disk";
    std::set<dev_t> disks;
    const auto on_disk = [&](const string& folder) {
        dev_t device{};
        const auto in_memory = files_in_memory(folder, &device);
        if (!in_memory && !said && o.contained() && !o.memory_plan)
            std::fprintf(stderr, "pineforge-run: nothing tells whether files in %s lie on a disk, so the files of this "
                         "run count in the container; if it is a disk, say so with %s disk, or %s=disk\n",
                         folder.c_str(), files_option, files_variable);
        disks.insert(device);
        return !in_memory.value_or(!said);
    };
    std::set<string> folders;
    for (const auto& file : {o.sink, o.totals})
        if (!file.empty()) folders.insert(fs::absolute(file).parent_path().string());
    if (!o.directory.empty()) folders.insert(o.directory);
    if (o.directory.empty() || o.rows_out) {
        // The engine takes this one by itself, and says so when there is none.
        try { folders.insert(scratch()); } catch (const Failure&) { return {}; }
    }
    if (const auto commands = env("PINEFORGE_COMMAND_SCRATCH_DIR"); !commands.empty()) folders.insert(commands);
    if (o.channel || o.supervised) folders.insert(channel_folder());
    for (const auto& folder : folders) if (!on_disk(folder)) return {};
    // The report can go into a file too. What a plan prints is no report.
    struct stat report{};
    if (!o.memory_plan && !::fstat(o.output, &report) && S_ISREG(report.st_mode) && !disks.count(report.st_dev)) {
        std::error_code error;
        const auto file = fs::read_symlink("/proc/self/fd/" + std::to_string(o.output), error);
        if (error || !on_disk(file.parent_path().string()) || !(said || disks.count(report.st_dev))) return {};
    }
    return disks;
}
// The file is written when the run is over, so all that can stand in its way is looked at first.
void check_trade_text(const Options& o) {
    if (o.jailed) invalid_request("error: --profile jailed refuses --trade-text: a jailed run writes no file");
    if (!o.sink.empty() || o.sink_fd >= 0 || o.supervised)
        invalid_request("error: --trade-text cannot be combined with --report-sink, --report-sink-fd or a report "
                        "channel: the engine can drop the trades that it has sent there; write the texts in a run "
                        "of its own, without them", 2);
    namespace fs = std::filesystem;
    std::error_code error;
    const auto file = fs::absolute(o.trade_text), folder = file.parent_path();
    if (fs::exists(fs::symlink_status(file, error)) || (!o.replay_path.empty() &&
        fs::weakly_canonical(file) == fs::weakly_canonical(fs::absolute(o.replay_path))))
        invalid_request("error: --trade-text requires a new output path", 2);
    if (!fs::is_directory(folder, error) || ::access(folder.c_str(), W_OK | X_OK))
        invalid_request("error: --trade-text parent directory must exist and be writable", 2);
}
Options options(int argc, char** argv, int output, bool supervised,
                const std::shared_ptr<SinkWriter>& sink) {
    Options o;
    string profile = env("PINEFORGE_RUN_JSON_PROFILE", "unjailed");
    o.supervised = supervised;
    if (supervised) {
        constexpr auto share = "PINEFORGE_REPORT_SHARE_FD";
        o.share_fd = private_fd(share);
        ::unsetenv(share);
    }
    o.output = output;
    if (sink) {
        o.private_writer = sink;
        o.sink_fd = sink->fd;
    }
    string chart, binary, inputs, overrides;
    constexpr auto aux_pair = "error: --aux-security-feed and --aux-security-input-tf must be set together";
    constexpr auto finer_pair =
        "error: --aux-security-finer-feed and --aux-security-finer-input-tf must be set together";
    for (int i = 1; i < argc; ++i) {
        string token = argv[i];
        const auto equals = token.find('=');
        const string key = token.substr(0, equals);
        auto arg = [&]() -> string {
            if (equals != token.npos) return token.substr(equals + 1);
            if (++i >= argc) throw Unsupported("missing value for " + key);
            return argv[i];
        };
        // A missing count is refused like an empty one.
        auto count = [&](int smallest) {
            return run_count(key, equals == token.npos && i+1 == argc ? string() : arg(), smallest);
        };
        auto filled = [&](const string& refusal) {
            const auto value = equals == token.npos && i+1 == argc ? string() : arg();
            if (value.empty()) invalid_request(refusal, 2);
            return value;
        };
        if (key == "--so") o.so = arg();
        else if (key == "--ohlcv") chart = arg();
        else if (key == "--ohlcv-bin") binary = arg();
        else if (key == "--verify-bin") {
            auto mode = arg();
            if (mode != "full" && mode != "sidecar") throw Unsupported(key);
            o.verify = mode == "full";
        }
        else if (key == "--inputs") inputs = arg();
        else if (key == "--overrides") overrides = arg();
        else if (key == "--input-tf") o.input_tf = trim(arg());
        else if (key == "--script-tf") o.script_tf = trim(arg());
        else if (key == "--chart-tz") o.zone = arg();
        else if (key == "--generated-cpp") o.cpp = arg();
        else if (key == "--transpiled") o.transpiled = truth(arg());
        else if (key == "--converter-warnings") o.converter_warnings = arg();
        else if (key == "--syminfo") o.info = arg();
        else if (key == "--market-profile") o.market = filled("error: --market-profile requires a name");
        else if (key == "--symbol-feeds") o.index = arg();
        else if (key == "--aux-security-feed" || key == "--aux-security-input-tf") {
            if (equals == token.npos && i+1 == argc) invalid_request(aux_pair, 2);
            auto& value = key == "--aux-security-feed" ? o.aux_feed : o.aux_input_tf;
            value = arg();
            if (value.empty()) invalid_request(aux_pair, 2);
        }
        else if (key == "--trade-start-ms") o.start = integer(key, arg(), false);
        else if (key == "--bar-magnifier") {
            const string given = trim(arg());
            o.magnify = given.empty() ? std::nullopt : std::optional<bool>(truth(given));
        }
        else if (key == "--magnifier-samples") o.samples = count(2);
        else if (key == "--magnifier-dist") {
            o.distribution = lowercase(trim(arg()));
            const vector<string> modes = {"uniform","cosine","triangle","endpoints","front_loaded","back_loaded"};
            const auto found = std::find(modes.begin(), modes.end(), o.distribution);
            const auto dist = found == modes.end() ? integer(key, o.distribution) : found - modes.begin();
            if (dist >= static_cast<int64_t>(modes.size()))
                invalid_request("error: invalid --magnifier-dist", 2);
            o.dist = static_cast<int>(dist);
        }
        else if (key == "--magnifier-volume-weighted") o.weighted = true;
        else if (key == "--tv-compat") tv_compat_gone(key);
        else if (key == "--max-symbol-feeds") o.feed_limit = integer(key, arg());
        else if (key == "--max-inventory-bytes") o.inventory_limit = integer(key, arg());
        else if (key == "--request-feed-inventory") o.inventory = arg();
        else if (key == "--run-phase-fd") {
            auto n = integer(key, arg());
            if (n < 3 || n > INT32_MAX)
                invalid_request("error: --run-phase-fd: invalid phase descriptor", 2);
            o.phase_fd = static_cast<int>(n);
        }
        else if (key == "--validate-window-only") o.validate_only = o.selected = true;
        else if (key == "--report-policy" || key == "--window-start-ms" || key == "--window-end-ms" ||
                 key == "--fed-start-ms" || key == "--preroll-bars") {
            o.selected = true;
            o.window[key] = arg();
        }
        else if (key == "--report-shape" || key == "--curve-point-budget" || key == "--results-digest")
            o.window[key] = arg();
        else if (key == "--limit-output-series") o.series_limit = integer(key, arg());
        else if (key == "--limit-array-elements") o.array_limit = integer(key, arg());
        else if (key == "--limit-matrix-elements") o.matrix_limit = integer(key, arg());
        else if (key == "--limit-map-pairs") o.map_limit = integer(key, arg());
        else if (key == "--limit-ta-lookback") o.lookback = integer(key, arg());
        else if (key == "--memory-limit" || key == "--process-memory-limit" || key == "--work-file-limit" ||
                 key == container_option || key == trades_option || key == "--chart-bars" || key == "--aux-bars") {
            if (equals == token.npos && i+1 == argc) invalid_request("error: " + key + " requires a value", 2);
            if (key == "--memory-limit") o.memory_limit = memory_bytes(key, arg());
            else if (key == "--process-memory-limit") set_limit(key, arg(), o.process_limit, o.process_limit_auto);
            else if (key == "--work-file-limit") set_limit(key, arg(), o.work_limit, o.work_limit_auto);
            else if (key == container_option) set_limit(key, arg(), o.container_limit, o.container_auto);
            else if (key == trades_option) o.closed_trades = trade_count(key, arg());
            else (key == "--chart-bars" ? o.chart_bars : o.aux_bars) =
                whole(key, arg(), "a whole number of bars", INT32_MAX);
        }
        else if (key == memory_record_option || key == files_option) {
            // Both count since the start.
            if (equals == token.npos && i+1 == argc) invalid_request("error: " + key + " requires a value", 2);
            const auto value = arg();
            if (key == memory_record_option) o.memory_record = true;
            else o.in_memory = says_memory(value);
        }
        else if (key == "--memory-plan") o.memory_plan = true;
        else if (key == "--profile") profile = arg();
        else if (key == "--bench") o.bench = true;
        else if (key == "--outputs") o.outputs = true;
        else if (key == "--limit-live-order-ids") {
            const string raw = arg();
            std::uint64_t n{};
            auto p = std::from_chars(raw.data(),raw.data()+raw.size(),n);
            if (p.ec != std::errc{} || p.ptr != raw.data()+raw.size()) throw Unsupported(key);
            o.live_limit = n;
        }
        else if (key == "--report-sink-fd") {
            auto n = integer(key, arg(), false);
            if (n < 3 || n > INT32_MAX)
                invalid_request("error: --report-sink-fd must be a descriptor number from 3 through INT_MAX",2);
            if (sink && n != sink->fd) invalid_request("error: conflicting private sink descriptor",2);
            o.sink_fd = static_cast<int>(n);
        }
        else if (key == "--capabilities-json") o.capabilities = true;
        else if (key == "--metrics-only") {
            o.metrics = equals != token.npos || (i+1 < argc && argv[i+1][0] != '-') ? arg() : "auto";
            if (o.metrics != "auto") throw Unsupported(key + " " + o.metrics);
        }
        else if (key == "--warmup") o.warmup = count(0);
        else if (key == "--repeats") o.repeats = count(1);
        else if (key == "--report-sink") o.sink = arg();
        else if (key == "--report-replay") o.replay = true;
        else if (key == "--report-replay-sink") { o.replay = true; o.replay_path = arg(); }
        else if (key == "--trade-text") {
            o.trade_text = equals == token.npos && i+1 == argc ? string() : arg();
            if (o.trade_text.empty()) invalid_request("error: --trade-text path must not be empty", 2);
        }
        else if (key == "--spill-dir") o.directory = std::filesystem::absolute(arg()).string();
        else if (key == "--run-id") o.identity = arg();
        else if (key == "--report-sink-format") {
            auto format = arg();
            if (format != "1" && format != "2") throw Unsupported(key);
            o.blocks = format == "2";
        }
        else if (!supervised && controls.count(key)) arg();
        else if (key == "--trade-totals") o.totals = filled("error: --trade-totals requires a value");
        else if (key == "--aux-security-finer-feed") o.finer_feed = filled(finer_pair);
        else if (key == "--aux-security-finer-input-tf") o.finer_input_tf = filled(finer_pair);
        else if (key == "--magnifier-chart")
            o.magnifier_chart = filled("error: --magnifier-chart requires a value");
        else throw Unsupported(key);
    }
    o.rows_out = o.sink_fd >= 0;
    // Only a plan comes here with a channel. Beside one the sink's descriptor belongs to the supervisor too.
    o.channel = !supervised && channel_requested(argc,argv);
    if (o.channel) {
        if (!o.memory_plan) throw Unsupported("a report channel without its supervisor");
        o.sink_fd = -1;
    }
    if (o.chart_bars || o.aux_bars) {
        if (!o.memory_plan) invalid_request("error: --chart-bars and --aux-bars require --memory-plan", 2);
        if ((o.chart_bars && !(chart.empty() && binary.empty())) || (o.aux_bars && !o.aux_feed.empty()))
            invalid_request("error: a number of bars takes the place of the file, not both", 2);
    }
    if (o.aux_feed.empty() != o.aux_input_tf.empty() && !o.aux_bars) invalid_request(aux_pair, 2);
    if (!o.aux_input_tf.empty()) {
        int seconds;
        try {
            seconds = internal::tf_to_clock_seconds(o.aux_input_tf);
        } catch (...) {
            seconds = 0;
        }
        if (seconds <= 0)
            invalid_request("error: --aux-security-input-tf " + o.aux_input_tf +
                            " is not a fixed positive timeframe", 2);
    }
    if (o.finer_feed.empty() != o.finer_input_tf.empty()) invalid_request(finer_pair, 2);
    if (!o.finer_feed.empty() && o.aux_feed.empty())
        invalid_request("error: --aux-security-finer-feed needs --aux-security-feed: "
                        "the second auxiliary feed is read only beside the first", 2);
    if (!o.magnifier_chart.empty() && !o.magnify.value_or(false))
        invalid_request("error: --magnifier-chart needs --bar-magnifier true", 2);
    if (!o.magnifier_chart.empty() && o.selected)
        invalid_request("error: selected-window mode does not take --magnifier-chart", 2);
    if (profile != "unjailed" && profile != "jailed")
        invalid_request("PINEFORGE_RUN_JSON_PROFILE must be unjailed or jailed");
    o.jailed = profile == "jailed";
    if (o.jailed && !o.totals.empty())
        invalid_request("error: --profile jailed refuses --trade-totals paths");
    if (!o.jailed && o.live_limit) invalid_request("--limit-live-order-ids requires the jailed profile");
    auto separate = [&](int fd, const string& option) {
        if (fd >= 3 && aliases(output,fd))
            invalid_request("error: " + option + " collides with the reserved report descriptor",2);
    };
    separate(o.sink_fd,"--report-sink-fd");
    separate(o.phase_fd,"--run-phase-fd");
    separate(5,"PF_SCRATCH_ARENA_FD");
    if (o.jailed && !o.sink.empty())
        invalid_request("error: --profile jailed refuses --report-sink paths; use --report-sink-fd");
    if (o.jailed && !o.directory.empty())
        invalid_request("error: --profile jailed refuses --spill-dir; supply the inherited scratch arena");
    if (const auto place = env(files_variable); !place.empty()) o.in_memory = says_memory(place);
    // A closed run has its files in its area, wherever that lies.
    if (o.jailed) o.in_memory = false;
    if (o.in_memory && !o.directory.empty())
        invalid_request(string("error: ") + files_option + " memory cannot be combined with --spill-dir: "
                        "files in memory are in no folder", 2);
    if (o.in_memory && env("PF_RUN_QUOTA_MODE") == "managed")
        invalid_request(string("error: ") + files_option + " memory cannot be combined with a quota of the host: "
                        "it counts the files on its disk", 2);
    if (o.sink_fd >= 0) {
        if (o.capabilities) invalid_request("error: --report-sink-fd requires execution, not --capabilities-json",2);
        if (o.sink_fd == 5) invalid_request("error: --report-sink-fd 5 collides with PF_SCRATCH_ARENA_FD",2);
        if (!o.sink.empty())
            invalid_request("error: --report-sink-fd and --report-sink are mutually exclusive",2);
        if (o.bench) invalid_request("error: --report-sink-fd requires one run; --bench reuses the stream",2);
        if (o.validate_only)
            invalid_request("error: --report-sink-fd requires execution, not --validate-window-only",2);
        if (o.phase_fd == o.sink_fd)
            invalid_request("error: --report-sink-fd and --run-phase-fd require different descriptors",2);
    }
    if (o.blocks && o.sink.empty() && !o.rows_out && !o.capabilities)
        invalid_request("error: --report-sink-format 2 requires --report-sink PATH or --report-sink-fd N",2);
    if (!o.trade_text.empty()) check_trade_text(o);
    if (!o.metrics.empty() && (o.selected || o.bench || o.outputs || o.capabilities || o.sink_fd >= 0 ||
        !o.index.empty() || !o.sink.empty() || !o.trade_text.empty() ||
        !o.inventory.empty() || o.phase_fd >= 0 || !o.window.keys.empty()))
        throw Unsupported("--metrics-only combination");
    constexpr auto process_name = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES";
    if (const auto value = std::getenv(process_name); value && !o.process_limited())
        set_limit(process_name, value, o.process_limit, o.process_limit_auto);
    if (const auto value = std::getenv(work_limit_variable); value && !o.work_limited())
        set_limit(work_limit_variable, value, o.work_limit, o.work_limit_auto);
    if (const auto value = std::getenv(container_name); value && !o.contained())
        set_limit(container_name, value, o.container_limit, o.container_auto);
    constexpr auto trades_name = "PINEFORGE_CLOSED_TRADES";
    if (const auto value = std::getenv(trades_name); value && !o.closed_trades)
        o.closed_trades = trade_count(trades_name, value);
    if (std::getenv(memory_record_variable)) o.memory_record = true;
    // These two start no run, so there is nothing to limit.
    if (o.capabilities || o.validate_only) {
        o.process_limit.reset();
        o.work_limit.reset();
        o.container_limit.reset();
        o.process_limit_auto = o.work_limit_auto = o.container_auto = o.memory_record = false;
        ::unsetenv(work_limit_variable);
    }
    if (o.contained() && (o.process_limited() || o.work_limited()))
        invalid_request(string("error: ") + container_option + " cannot be combined with --process-memory-limit "
                        "or --work-file-limit: it sets both", 2);
    if (o.jailed && o.work_limited())
        invalid_request("error: --work-file-limit cannot be combined with --profile jailed: "
                        "its scratch area has a size of its own", 2);
    constexpr auto area_name = "PF_SCRATCH_ARENA_BYTES";
    if (const auto value = std::getenv(area_name); value && *value && o.counted())
        o.area = memory_bytes(area_name, value);
    if (o.counted() || o.work_limit_auto) {
        const bool shared = o.contained() && !o.memory_plan; // a run in its container
        const std::pair<bool, const char*> uncounted[] = {
            {o.bench, "--bench: it repeats the run"},
            {o.replay, "--report-replay: the engine keeps rows for it that have no number"},
            {!o.metrics.empty(), "--metrics-only: the engine keeps the report rows, which have no number"},
            {!o.trade_text.empty(), "--trade-text: the engine keeps the report rows, which have no number"},
            {o.capabilities, "--capabilities-json"}, {o.validate_only, "--validate-window-only"},
            {o.memory_plan && o.sink_fd >= 0, "--report-sink-fd: a plan writes no rows"},
            {shared && !o.jailed && std::getenv("PF_SCRATCH_ARENA_FD"),
             "a scratch area without --profile jailed: the engine does not count its files beside it"},
            {shared && env("PF_RUN_QUOTA_MODE") == "managed",
             "a quota of the host: the engine does not count its files beside it"}};
        for (const auto& [set, reason] : uncounted)
            if (set) invalid_request(string("error: ") + (o.memory_plan ? "--memory-plan" :
                                     o.contained() ? container_option :
                                     o.limited() ? "the process memory limit" :
                                     o.memory_record ? "the memory record" : "--work-file-limit auto")
                                     + " cannot be combined with " + reason
                                     + (string(reason).rfind("--trade-text", 0) == 0
                                            ? "; run without the limit when you need the texts" : ""), 2);
    }
    if (o.container_auto) {
        o.container_limit = system_limit();
        if (!o.container_limit && !o.memory_plan)
            invalid_request(string("error: ") + container_option + " auto: the system has set no memory limit "
                            "for this container; write its memory in bytes in place of auto", 2);
    }
    if (!env("PINEFORGE_TV_COMPAT").empty()) tv_compat_gone("PINEFORGE_TV_COMPAT");
    if (!o.lookback) o.lookback = env_limit("PINEFORGE_LIMIT_TA_LOOKBACK");
    if (!o.array_limit) o.array_limit = env_limit("PINEFORGE_LIMIT_ARRAY_ELEMENTS");
    if (!o.matrix_limit) o.matrix_limit = env_limit("PINEFORGE_LIMIT_MATRIX_ELEMENTS");
    if (!o.map_limit) o.map_limit = env_limit("PINEFORGE_LIMIT_MAP_PAIRS");
    if (!o.inventory_limit) o.inventory_limit = env_limit("PINEFORGE_MAX_INVENTORY_BYTES");
    constexpr auto memory_name = "PINEFORGE_MEMORY_LIMIT_BYTES";
    // The flag wins: beside it the variable is not even checked.
    if (const auto value = std::getenv(memory_name); value && !o.memory_limit)
        o.memory_limit = memory_bytes(memory_name, value);
    if (o.so.empty()) {
        // Like run_json.py, the record says "arguments" when the chart bars are missing too.
        const bool no_chart = !o.capabilities && chart.empty() && binary.empty() && o.index.empty();
        std::fputs("pineforge-run: unsupported mode: missing --so\n", stderr);
        throw Failure("missing --so", "run_request_invalid",
                      object({{"option", no_chart ? "arguments" : "so"}}), 2);
    }
    if (!chart.empty() && !binary.empty()) throw Unsupported("--ohlcv and --ohlcv-bin");
    o.binary = !binary.empty();
    o.chart = o.binary ? binary : chart;
    o.inputs = pairs(inputs, "inputs");
    o.overrides = pairs(overrides, "overrides");
    if (o.directory.empty() && !o.jailed && !o.capabilities && !o.memory_plan && o.sink_fd < 0)
        o.directory = o.in_memory ? memory_folder() : scratch();
    o.found_limit = found_limit(o);
    if (o.process_limited() || o.container_limit || o.found_limit) o.disks = disks_of(o);
    look_at_files(o);
    return o;
}
} // namespace
string disk_folder(const Options& o) {
    if (o.jailed || o.in_memory || std::getenv("PF_SCRATCH_ARENA_FD")) return {};
    string folder = o.directory;
    if (folder.empty()) {
        // The engine takes the same one by itself, and says so when there is none.
        try { folder = scratch(); } catch (const Failure&) { return {}; }
    }
    const bool said = env(files_variable) == "disk";
    return files_in_memory(folder).value_or(!said) ? string() : folder;
}
} // namespace pineforge::batch

int main(int argc, char** argv) {
    using namespace pineforge::batch;
#if defined(PINEFORGE_TEST_PROGRAM) && defined(__linux__)
    take_test_container();
#endif
    if (!place_work_files(argc,argv)) {
        std::perror("pineforge-run: --work-files");
        return 1;
    }
    const bool supervised = env("PINEFORGE_REPORT_PRODUCER") == "supervised/v1";
    if (!supervised) {
        int rc = dispatch_channel(argc,argv);
        if (rc >= 0) return rc;
    }
    std::signal(SIGPIPE, SIG_IGN);
    if (argc > 1 && string_view(argv[1]) == "csv2bin") {
        try { return convert(argc,argv); }
        catch (const std::exception& e) {
            const auto* failure = dynamic_cast<const Failure*>(&e);
            const auto line = object({{"engine","pineforge"},{"error",e.what()},
                {"code",failure ? failure->code : "run_request_invalid"},
                {"args",failure ? failure->args : object({{"option","arguments"}})}}).dump() + "\n";
            std::fputs(line.c_str(),stderr);
            return 2;
        }
    }
    if (const auto printed = pineforge::runner::print_market_profiles(argc,argv,"pineforge-run")) return *printed;
    int output = -1;
    std::shared_ptr<SinkWriter> private_writer;
    if (supervised) {
        auto fail = [](const char* message) {
            std::fprintf(stderr,"run_json: %s\n",message);
            return 1;
        };
        if (!std::getenv("PINEFORGE_REPORT_CANDIDATE_FD")) return fail("missing private candidate destination");
        output = private_fd("PINEFORGE_REPORT_CANDIDATE_FD");
        if (std::getenv("PINEFORGE_REPORT_NATIVE_SINK_FD")) {
            int fd = private_fd("PINEFORGE_REPORT_NATIVE_SINK_FD");
            if (fd < 0) return fail("invalid private native sink descriptor");
            private_writer = std::make_shared<SinkWriter>(fd);
        }
        ::unsetenv("PINEFORGE_REPORT_PRODUCER");
        ::unsetenv("PINEFORGE_REPORT_CANDIDATE_FD");
        ::unsetenv("PINEFORGE_REPORT_NATIVE_SINK_FD");
        if (output < 0) return fail("report channel setup failed: invalid private candidate descriptor");
        if (::fcntl(output,F_SETFD,FD_CLOEXEC) < 0)
            return fail("report channel setup failed: [Errno 9] Bad file descriptor");
        if (aliases(output,1) || aliases(output,2))
            return fail("report channel setup failed: candidate aliases producer diagnostics");
        if (private_writer) {
            int fd = private_writer->fd;
            if (::fcntl(fd,F_SETFD,FD_CLOEXEC) < 0)
                return fail("report channel setup failed: [Errno 9] Bad file descriptor");
            if (aliases(fd,output) || aliases(fd,1) || aliases(fd,2))
                return fail("report channel setup failed: native sink aliases another producer channel");
        }
    } else output = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 6);
    if (output < 0 || (!supervised && ::dup2(STDERR_FILENO, STDOUT_FILENO) < 0)) {
        std::fputs("pineforge-run: report channel setup failed\n", stderr);
        return 1;
    }
    bool publishing = false;
    int status = 1;
    std::optional<std::int64_t> closed; // trades of a report that is out
    string code;                        // of a failure
    try {
        start_memory_record(argc,argv);
        auto o = options(argc,argv,output,supervised,private_writer);
        Clock clock;
        Window window(o);
        Phases phases(clock, o);
        Report result = execute(o, clock, phases, window);
        if (private_writer) private_writer->finish();
        if (!phases.enabled) clock.finish();
        publishing = true;
        result.publish([&, file = is_file(output)](string_view bytes) {
            write_all(output,bytes);
            check(!file || !pineforge::detail::pages_written(output,bytes.size()), "short report write");
        });
        phases.advance(4);
        if (phases.enabled) clock.finish();
        closed = result.closed;
        status = 0;
    } catch (const Unsupported& error) {
        std::fprintf(stderr, "pineforge-run: unsupported mode: %s\n", error.what());
        code = "run_request_invalid";
        status = 2;
    } catch (const std::exception& error) {
        private_writer.reset();
        code = "harness_internal_error";
        if (publishing) {
            std::fprintf(stderr, "pineforge-run: report write failed: %s\n", error.what());
        } else {
            try {
                auto failure = dynamic_cast<const Failure*>(&error);
                if (failure) status = failure->status;
                if (failure) code = failure->code.empty() ? "engine_unclassified_error" : failure->code;
                auto doc = object({{"engine", "pineforge"}, {"error", error.what()}});
                if (!failure || !failure->code.empty()) {
                    doc["code"] = failure ? failure->code : "harness_internal_error";
                    doc["args"] = failure ? failure->args : object();
                    if (failure && failure->code == "report_sink_failed") {
                        for (auto name : {"reason","high_water_bytes","arena_bytes"})
                            if (failure->args.has(name)) doc[name] = failure->args.at(name);
                    }
                    if (failure && failure->code == "run_aborted") {
                        if (failure->args.has("bars_count"))
                            doc["bars"] = object({{"count",failure->args.at("bars_count")}});
                        if (failure->args.has("strategy_started"))
                            doc["strategy_started"] = failure->args.at("strategy_started");
                    }
                }
                write_all(output, doc.dump() + "\n");
                // An unreadable chart names its path and the system's error on stderr too.
                if (failure && failure->code == "chart_bars_unreadable"
                    && failure->args.get("reason").value == "io")
                    std::fprintf(stderr, "run_json: %s\n", failure->what());
            } catch (...) {
                std::fputs("pineforge-run: failure publication failed\n", stderr);
            }
        }
    }
    // Before the report's end is seen, so that a reader finds both.
    write_memory_record(closed, code.empty() ? nullptr : code.c_str());
    if (::close(output) < 0) return 1;
    return status;
}
