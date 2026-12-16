#include "entry_amount_fixture.hpp"

#include <iostream>
#include <variant>
#include <vector>

namespace {
using namespace entry_amount;

class Book final : public Host {
public:
    Book() : Host(Amount::Fixed) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("long", true, missing, missing, 2);
        if (last_bar == 1) {
            // Rule 14: both are working sells. The exit takes two off the
            // five-unit reversal before the higher limit is reached.
            strategy_exit("take", "long", 102, missing, missing, missing, missing,
                          100, "", missing, "G");
            strategy_entry("turn", false, 104, missing, 3, "", "G", 2);
        }
        if (last_bar == 3) {
            // The last member has filled. Reusing G starts a new group.
            strategy_exit("cover", "turn", 98, missing, missing, missing, missing,
                          100, "", missing, "G");
        }
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        Host::on_native_applied_event(event, context);
        groups.push_back(event.request().group);
    }

    std::vector<no::Group> groups;
};
} // namespace

int main() {
    Book book;
    const bool done = book.completed({flat(0, 100), flat(1, 100), bar(2, 100, 103, 100, 100),
                                      bar(3, 100, 105, 100, 100), bar(4, 100, 100, 97, 100)});
    const auto& fills = book.fills;
    if (!done || book.last_run_status() != 0 || fills.size() != 4 || book.groups.size() != 4) {
        std::cerr << "NOT COMPARED: completed " << done << "/1, last bar " << book.last_bar
                  << "/4, status " << book.last_run_status() << "/0, error '" << book.last_error()
                  << "'/'', fills " << fills.size() << "/4, group records " << book.groups.size()
                  << "/4\n";
        return 1;
    }
    if (fills[0].id != "long" || fills[1].id != "take" || fills[2].id != "turn"
        || fills[3].id != "cover") {
        std::cerr << "NOT COMPARED: expected long take turn cover, got";
        for (const auto& fill : fills) std::cerr << ' ' << fill.id;
        std::cerr << '\n';
        return 1;
    }
    if (fills[1].closed != 2 || fills[2].opened != -3 || fills[3].closed != 3) {
        std::cerr << "FAIL: expected take 2, turn -3, cover 3; got " << fills[1].closed << ", "
                  << fills[2].opened << ", " << fills[3].closed << '\n';
        return 1;
    }
    const auto* take = std::get_if<no::Member>(&book.groups[1]);
    const auto* turn = std::get_if<no::Member>(&book.groups[2]);
    const auto* cover = std::get_if<no::Member>(&book.groups[3]);
    if (!take || !turn || !cover || take->effect != no::GroupEffect::Reduce
        || turn->effect != no::GroupEffect::Reduce || cover->effect != no::GroupEffect::Reduce) {
        std::cerr << "FAIL: expected three reduce members for take, turn and cover\n";
        return 1;
    }
    if (!take->group || take->group != turn->group || take->cohort == turn->cohort
        || !cover->group || cover->group == turn->group) {
        std::cerr << "FAIL: expected take and turn to be siblings, then a fresh group for cover;"
                     " got group/cohort " << take->group << '/' << take->cohort << ", "
                  << turn->group << '/' << turn->cohort << ", "
                  << cover->group << '/' << cover->cohort << '\n';
        return 1;
    }
    return 0;
}
