#pragma once
// For the engine's own use: these names can change with any version.
//
// What a strategy keeps itself from one calculation to the next: the members of
// its own class, by the line of the class (line.hpp). The engine calls it for a
// run that is saved, and for one that is loaded:
//
//     bool save_script_state(pineforge::save::Writer& out) const override {
//         pineforge::save::write_members(out, *this);
//         return true;
//     }
//     bool load_script_state(pineforge::save::Reader& in) override {
//         pineforge::save::read_members(in, *this);
//         return true;
//     }
//
// The saved bytes hold no names. They are good for the very same build of the
// strategy and for no other.
//
// A strategy written by hand that forgets to name a member: after a load that member
// has its first value again, and neither the state number nor the report notices it
// before a trade differs. A converted script can't forget one, the converter writes
// the line.
#include <pineforge/save/value.hpp>

namespace pineforge::save {

// Every member gets its number before the first value is written, so that a
// pointer can also name a member that comes after it.
template<class Strategy>
void write_members(Writer& out, const Strategy& strategy) {
    each_member(strategy, [&out](const auto& member) { give_number(out, member); });
    each_member(strategy, [&out](const auto& member) { save::write(out, member); });
}
template<class Strategy>
void read_members(Reader& in, Strategy& strategy) {
    each_member(strategy, [&in](auto& member) { give_number(in, member); });
    each_member(strategy, [&in](auto& member) { save::read(in, member); });
}

} // namespace pineforge::save
