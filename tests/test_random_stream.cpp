// math::RandomStream gives the numbers of java.util.Random. The documentation
// of that class states the whole rule:
//
//   a seed S begins with   state = (S xor 0x5DEECE66D) mod 2^48
//   one step is            state = (state * 0x5DEECE66D + 11) mod 2^48
//   nextDouble() takes two steps: a = the top 26 bits of the first state,
//   b = the top 27 bits of the second, and gives (a * 2^27 + b) / 2^53
//
// By hand for seed 42:
//
//   begin      42 xor 5DEECE66D              = 0005DEECE647
//   step 1     0005DEECE647 * 5DEECE66D + 11 = BA419D35D646   a = 48825972
//   step 2     BA419D35D646 * 5DEECE66D + 11 = 0DFE8AF71FD9   b =  7337047
//   number 1   (48825972 * 2^27 + 7337047) / 2^53 = 0.7275636800328681
//
// a is BA419D35D646 / 2^22 and b is 0DFE8AF71FD9 / 2^21, without remainders.
// The table below holds the two states of every number, worked out the same
// way, and the number to ten digits.

#include <pineforge/math.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>

using namespace pineforge;

static int failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

struct Worked {
    std::uint64_t first;    // the state after the first step
    std::uint64_t second;   // the state after the second step
    double number;          // the number, to ten digits
};

struct WorkedSeed {
    std::int64_t seed;
    Worked draws[5];
};

static const WorkedSeed kWorked[] = {
    {17,   // begins with 0005DEECE67C
     {{0xBB78C4418AD7, 0xCBC3E2D94796, 0.7323115140},
      {0xB286DF1C3EE9, 0x97056C581F40, 0.6973704784},
      {0x153C9C98CE4B, 0x66BA2D8B37FA, 0.0829561115},
      {0xD0F4DF09717D, 0xFD357837A044, 0.8162364511},
      {0x0B5CE05C54FF, 0xD7ECF8C14A9E, 0.0443859375}}},
    {42,   // begins with 0005DEECE647
     {{0xBA419D35D646, 0x0DFE8AF71FD9, 0.7275636800},
      {0xAEE7BBE18570, 0x0C45C02870BB, 0.6832234718},
      {0x4F083CE401AA, 0xF12BBB4B716D, 0.3087194553},
      {0x46EE9D833974, 0xB52C856DAE6F, 0.2770784901},
      {0xAA616ABEFF4E, 0x17610C9AC841, 0.6655489518}}},
    {71,   // begins with 0005DEECE62A
     {{0xB9975C5FBBED, 0xDB4A1C15F1F4, 0.7249658384},
      {0x999A51A93CEF, 0x47994021ABCE, 0.6000109655},
      {0xD8EB94993AC1, 0x07CA77F36A38, 0.8473446672},
      {0xF6943FB289E3, 0x6BF27E2AA7B2, 0.9631995920},
      {0x66D2FEEB52D5, 0x09CC08F9A2BC, 0.4016570306}}},
    {-1,   // begins with FFFA21131992
     {{0x44D96CB30F35, 0x708722C3179C, 0.2689426309},
      {0x032420173577, 0x8C4BFF9EADB6, 0.0122699819},
      {0xA97E5E697A89, 0x99CDBB4C4260, 0.6620844841},
      {0x6A9BB39A82EB, 0x6637C50CE01A, 0.4164383173},
      {0xD37F9BCAC71D, 0x0E7938F6D564, 0.8261659005}}},
    {std::int64_t{1} << 40,   // begins with 0105DEECE66D
     {{0x2820B4600A74, 0x3DD95138AB6F, 0.1567490286},
      {0xF293CB7AB84E, 0xAC3970BE8D41, 0.9475676667},
      {0xE02DC9F68AB8, 0x481DF03A6063, 0.8756986749},
      {0x91E970B7FC32, 0x3EF425034D55, 0.5699682570},
      {0xA5F8BA3E4B3C, 0x5112A76DF097, 0.6483265209}}},
};

static bool to_ten_digits(double actual, double expected) {
    return std::abs(actual - expected) < 0.51e-10;
}

// The next number for a seed that is worked out on each bar. From 0 to 1 it is
// the generator's own.
static double next(math::RandomStream& stream, std::int64_t seed) {
    return stream.draw(0.0, 1.0, seed);
}

static void test_first_numbers_of_five_seeds() {
    std::printf("test_first_numbers_of_five_seeds\n");
    for (const WorkedSeed& worked : kWorked) {
        math::RandomStream stream;
        for (const Worked& draw : worked.draws) {
            const std::uint64_t a = draw.first >> 22;
            const std::uint64_t b = draw.second >> 21;
            const double expected =
                static_cast<double>(a * 134217728 + b) / 9007199254740992.0;
            const double actual = next(stream, worked.seed);
            CHECK(actual == expected);
            CHECK(to_ten_digits(actual, draw.number));
        }
    }
}

// Four numbers far down the stream of seed 17.
static void test_numbers_far_down_the_stream() {
    std::printf("test_numbers_far_down_the_stream\n");
    math::RandomStream stream;
    for (int draw = 1; draw < 29285; ++draw) {
        next(stream, 17);
    }
    for (const double expected : {0.4491153724, 0.3790962198, 0.9593627593, 0.0592926190}) {
        const double actual = next(stream, 17);
        CHECK(to_ten_digits(actual, expected));
    }
}

// The same rule once more, on three digits of 16 bits as in a multiplication
// on paper: 0x5DEECE66D is 5, DEEC, E66D.
struct OnPaper {
    std::uint64_t high = 0;
    std::uint64_t middle = 0;
    std::uint64_t low = 0;

    void begin(std::uint64_t seed) {
        high = ((seed >> 32) & 0xFFFF) ^ 0x5;
        middle = ((seed >> 16) & 0xFFFF) ^ 0xDEEC;
        low = (seed & 0xFFFF) ^ 0xE66D;
    }

    void step() {
        const std::uint64_t ones = low * 0xE66D + 11;
        const std::uint64_t tens = middle * 0xE66D + low * 0xDEEC + (ones >> 16);
        const std::uint64_t hundreds =
            high * 0xE66D + middle * 0xDEEC + low * 5 + (tens >> 16);
        low = ones & 0xFFFF;
        middle = tens & 0xFFFF;
        high = hundreds & 0xFFFF;
    }

    double number() {
        step();
        const double a = static_cast<double>(high * 1024 + (middle >> 6));
        step();
        const double b = static_cast<double>(high * 2048 + (middle >> 5));
        return a / 67108864.0 + b / 9007199254740992.0;
    }
};

static void test_ten_thousand_numbers_against_a_second_way() {
    std::printf("test_ten_thousand_numbers_against_a_second_way\n");
    math::RandomStream stream;
    OnPaper paper;
    paper.begin(17);
    int different = 0;
    for (int draw = 0; draw < 10000; ++draw) {
        const double actual = next(stream, 17);
        const double expected = paper.number();
        if (actual != expected) ++different;
    }
    CHECK(different == 0);
}

// All 64 bits are given, and the low 48 of them count: 2^50 + 17 is 17.
static void test_the_low_48_bits_of_a_seed_count() {
    std::printf("test_the_low_48_bits_of_a_seed_count\n");
    math::RandomStream stream;
    for (const Worked& draw : kWorked[0].draws) {
        const double actual = next(stream, (std::int64_t{1} << 50) + 17);
        CHECK(to_ten_digits(actual, draw.number));
    }
    // It is the stream of 17 itself, so 17 goes on with the sixth number.
    OnPaper paper;
    paper.begin(17);
    for (int draw = 0; draw < 5; ++draw) paper.number();
    CHECK(next(stream, 17) == paper.number());
}

// An na seed draws the numbers of Java's seed 0.
static void test_a_seed_that_is_na() {
    std::printf("test_a_seed_that_is_na\n");
    math::RandomStream stream;
    OnPaper paper;
    paper.begin(0);
    for (const double expected :
         {0.7309677874, 0.2405364157, 0.6374174254, 0.5504370051, 0.5975452778}) {
        const double actual = next(stream, na<std::int64_t>());
        CHECK(actual == paper.number());
        CHECK(to_ten_digits(actual, expected));
    }
}

static void test_two_streams_side_by_side() {
    std::printf("test_two_streams_side_by_side\n");
    math::RandomStream left;
    math::RandomStream right;
    for (int draw = 0; draw < 3; ++draw) {
        const double of_17 = next(left, 17);
        const double of_71 = next(right, 71);
        CHECK(to_ten_digits(of_17, kWorked[0].draws[draw].number));
        CHECK(to_ten_digits(of_71, kWorked[2].draws[draw].number));
    }
}

// A place that has met seeds 17, 71 and 42 is copied after two rounds. The
// original and the copy both go on with the third number of each seed.
static void test_a_copy_goes_on_by_itself() {
    std::printf("test_a_copy_goes_on_by_itself\n");
    const WorkedSeed* const met[] = {&kWorked[0], &kWorked[2], &kWorked[1]};
    math::RandomStream stream;
    for (int draw = 0; draw < 2; ++draw)
        for (const WorkedSeed* worked : met) next(stream, worked->seed);
    math::RandomStream copy = stream;
    for (math::RandomStream* one : {&stream, &copy}) {
        for (int draw = 2; draw < 5; ++draw) {
            for (const WorkedSeed* worked : met) {
                const double actual = next(*one, worked->seed);
                CHECK(to_ten_digits(actual, worked->draws[draw].number));
            }
        }
    }
}

// One place, two seeds. Each seed has a stream of its own, and a seed that
// comes back takes the next number of it. The second way gives the expected
// numbers; the first three of seed 5 stand here to ten digits.
static void test_a_seed_that_comes_back_goes_on() {
    std::printf("test_a_seed_that_comes_back_goes_on\n");
    OnPaper five;
    five.begin(5);
    for (const double expected : {0.7305198636, 0.0882584097, 0.4889045499}) {
        CHECK(to_ten_digits(five.number(), expected));
    }
    const std::int64_t rows[][10] = {
        {5, 6, 5, 6, 5, 6, 5, 6, 5, 6},
        {5, 5, 5, 6, 6, 6, 5, 5, 5, 5},
        {71, 17, 17, 17, 17, 71, 71, 71, 71, 71},
    };
    for (const auto& seeds : rows) {
        math::RandomStream stream;
        std::map<std::int64_t, OnPaper> papers;
        for (const std::int64_t seed : seeds) {
            const auto [paper, first] = papers.try_emplace(seed);
            if (first) paper->second.begin(static_cast<std::uint64_t>(seed));
            CHECK(next(stream, seed) == paper->second.number());
        }
    }
}

// A seed that is worked out as 0 begins no stream: it goes on with the one that
// the place drew from last. Before its first seed a place stands at state 0, as
// OnPaper does before it begins. TradingView's recordings show both. Each row
// holds the seeds of ten bars, and below them the seed whose stream gives the
// number, 0 for the one from state 0.
static void test_a_seed_worked_out_as_0_goes_on() {
    std::printf("test_a_seed_worked_out_as_0_goes_on\n");
    OnPaper empty;
    for (const double expected :
         {0.0000000000, 0.0416310009, 0.3646022393, 0.0922976507, 0.5267502733}) {
        CHECK(to_ten_digits(empty.number(), expected));
    }
    const std::int64_t none = na<std::int64_t>();
    const std::int64_t rows[][2][10] = {
        {{0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
         {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
        {{0, 17, 0, 17, 0, 17, 0, 17, 0, 17},
         {0, 17, 17, 17, 17, 17, 17, 17, 17, 17}},
        {{5, 0, 6, 0, 5, 0, 6, 0, 5, 0},
         {5, 5, 6, 6, 5, 5, 6, 6, 5, 5}},
        {{0, 0, 0, 0, 5, 0, 5, 0, 5, 0},
         {0, 0, 0, 0, 5, 5, 5, 5, 5, 5}},
        {{none, 5, none, 5, none, 5, none, 5, none, 5},
         {none, 5, none, 5, none, 5, none, 5, none, 5}},
        {{5, none, 0, 5, none, 0, 5, none, 0, 5},
         {5, none, none, 5, none, none, 5, none, none, 5}},
        {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9},
         {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}},
    };
    for (const auto& [seeds, streams] : rows) {
        math::RandomStream stream;
        std::map<std::int64_t, OnPaper> papers;
        for (int bar = 0; bar < 10; ++bar) {
            const auto [paper, first] = papers.try_emplace(streams[bar]);
            if (first && streams[bar] != 0)
                paper->second.begin(static_cast<std::uint64_t>(streams[bar]));
            CHECK(next(stream, seeds[bar]) == paper->second.number());
        }
    }
}

// A seed that is new on every bar gives the first number of each seed: here
// 100, 101, 102 and so on. A second round gives the second numbers, so no
// stream is lost while the table grows. With room for one page in memory the
// table goes to a work file and gives the same numbers.
static void test_a_new_seed_on_every_bar() {
    std::printf("test_a_new_seed_on_every_bar\n");
    for (const WindowCacheCapacity room : {WindowCacheCapacity{}, WindowCacheCapacity{1}}) {
        WindowCacheScope scope(room);
        math::RandomStream stream;
        int different = 0;
        for (int round = 1; round <= 2; ++round) {
            for (std::int64_t bar = 0; bar < 5000; ++bar) {
                OnPaper paper;
                paper.begin(static_cast<std::uint64_t>(bar + 100));
                double expected = paper.number();
                if (round == 2) expected = paper.number();
                const double actual = next(stream, bar + 100);
                if (actual != expected) ++different;
            }
        }
        CHECK(different == 0);
    }
}

static std::uint64_t counted_bytes(const math::RandomStream& stream) {
    OwnedStorage seen;
    observe_owned_storage(seen, stream);
    CHECK(seen.usage().complete());
    return seen.usage().resident_bytes();
}

// The first seed lies in the object. The others lie in a table of slots with
// 16 bytes each, a seed and a state. At most three quarters of it are in use.
static void test_the_memory_of_further_seeds_is_counted() {
    std::printf("test_the_memory_of_further_seeds_is_counted\n");
    math::RandomStream stream;
    next(stream, 17);
    CHECK(counted_bytes(stream) == 0);
    // Six more seeds. When they come back they take no more memory.
    for (int round = 0; round < 2; ++round) {
        for (std::int64_t seed = 1; seed <= 6; ++seed) next(stream, seed);
        CHECK(counted_bytes(stream) == 8 * 16);
    }
    next(stream, 7);
    CHECK(counted_bytes(stream) == 16 * 16);
}

static void test_min_and_max() {
    std::printf("test_min_and_max\n");
    // 10 + 0.7323115140 * (20 - 10)
    math::RandomStream upward;
    CHECK(std::abs(upward.draw(10.0, 20.0, 17, 0) - 17.323115140) < 1e-9);
    // max below min: 5 + 0.73231151396 * (-5 - 5)
    math::RandomStream downward;
    CHECK(to_ten_digits(downward.draw(5.0, -5.0, 17, 0), -2.3231151396));
}

// An na end gives na, and the number is taken all the same. Every second draw
// has one here, so the others show the numbers 1, 3, 5, 7 and 9.
static void test_an_end_that_is_na() {
    std::printf("test_an_end_that_is_na\n");
    math::RandomStream stream;
    OnPaper paper;
    paper.begin(17);
    for (int pair = 0; pair < 5; ++pair) {
        CHECK(next(stream, 17) == paper.number());
        const double min = pair % 2 ? 0.0 : na<double>();
        const double max = pair % 2 ? na<double>() : 1.0;
        CHECK(is_na(stream.draw(min, max, 17, 0)));
        paper.number();
    }
}

// The range is min + u * (max - min), in this order and to the last bit. For
// -3 to 7 that is -3 + u * 10. min * (1 - u) + max * u rounds otherwise.
static void test_a_range_to_the_last_bit() {
    std::printf("test_a_range_to_the_last_bit\n");
    math::RandomStream stream;
    OnPaper paper;
    paper.begin(17);
    int other_way = 0;
    for (int draw = 0; draw < 100; ++draw) {
        const double u = paper.number();
        const double scaled = u * 10.0;
        const double expected = -3.0 + scaled;
        const double actual = stream.draw(-3.0, 7.0, 17, 0);
        CHECK(actual == expected);
        const double from_min = -3.0 * (1.0 - u);
        const double from_max = 7.0 * u;
        if (from_min + from_max != expected) ++other_way;
    }
    CHECK(other_way > 0);
}

// A seed that is fixed and 0 is no seed.
static void test_without_a_seed() {
    std::printf("test_without_a_seed\n");
    // The start comes from the place alone, so the same place draws the same
    // numbers again.
    math::RandomStream one;
    math::RandomStream again;
    for (int draw = 0; draw < 5; ++draw) {
        const double actual = one.draw(0.0, 1.0, 0, 3);
        CHECK(actual >= 0.0 && actual < 1.0);
        CHECK(actual == again.draw(0.0, 1.0, 0, 3));
    }
    // It has a stream of its own and never goes on with that of a seed.
    math::RandomStream mixed;
    math::RandomStream alone;
    CHECK(mixed.draw(0.0, 1.0, 0, 3) == alone.draw(0.0, 1.0, 0, 3));
    CHECK(to_ten_digits(mixed.draw(0.0, 1.0, 17, 3), 0.7323115140));
    CHECK(mixed.draw(0.0, 1.0, 0, 3) == alone.draw(0.0, 1.0, 0, 3));
    // Every place begins elsewhere.
    std::set<double> first_numbers;
    for (std::uint32_t place = 0; place < 100; ++place) {
        math::RandomStream stream;
        first_numbers.insert(stream.draw(0.0, 1.0, 0, place));
    }
    CHECK(first_numbers.size() == 100);
}

int main() {
    test_first_numbers_of_five_seeds();
    test_numbers_far_down_the_stream();
    test_ten_thousand_numbers_against_a_second_way();
    test_the_low_48_bits_of_a_seed_count();
    test_a_seed_that_is_na();
    test_two_streams_side_by_side();
    test_a_copy_goes_on_by_itself();
    test_a_seed_that_comes_back_goes_on();
    test_a_seed_worked_out_as_0_goes_on();
    test_a_new_seed_on_every_bar();
    test_the_memory_of_further_seeds_is_counted();
    test_min_and_max();
    test_an_end_that_is_na();
    test_a_range_to_the_last_bit();
    test_without_a_seed();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all random stream tests passed\n");
    return 0;
}
