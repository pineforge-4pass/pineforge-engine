#!/usr/bin/env python3
"""What a strategy's own object file holds although the library has it.

The container compiles every strategy before it runs it. A function that every strategy uses and
whose body stands in a header is compiled again each time, and the text of every header that a
strategy includes is read again each time. So the teardown of the script host, the settings that
wait for the end of a run, the checks of a strategy's inputs, its log lines, the storage of a
series of numbers and all that a script's drawings do stand in the library, and a strategy reads
neither the order machine nor the two stores that only the library uses nor the stream headers.
Without optimization each such function has a name of its own in the object file, whatever the
compiler would have made of it.
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

# The calls that the converter writes into every strategy, and into every one that draws.
STRATEGY = '''\
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/log.hpp>
#include <pineforge/drawing.hpp>
#include <pineforge/save/drawing.hpp>
#include <optional>

namespace settings = pineforge::checked_settings;

// A script that draws has all four kinds, whatever it draws.
struct Drawn {
    pineforge::DrawingArena<pineforge::LineRec> lines{pineforge::StandingDrawings{}};
    pineforge::DrawingArena<pineforge::BoxRec> boxes{pineforge::StandingDrawings{}};
    pineforge::DrawingArena<pineforge::LabelRec> labels{pineforge::StandingDrawings{}};
    pineforge::DrawingArena<pineforge::LinefillRec> fills{pineforge::StandingDrawings{}};
};

class Strategy final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const pineforge::Bar& bar) override {
        closes_.push(bar.close);
        if (get_input_int("Length", 3) > 2 && closes_[1] < bar.close) strategy_entry("Long", true);
        else pineforge::pine_log_info("short");
        draw(bar);
    }
    void draw(const pineforge::Bar& bar) {
        using namespace pineforge;
        const Line line = pf_line_new(drawn_.lines, 1, bar.low, 2, bar.high);
        pf_line_set_xy1(drawn_.lines, line, 3, bar.open);
        pf_box_delete(drawn_.boxes, pf_box_new(drawn_.boxes, 1, bar.high, 2, bar.low));
        const Label label = pf_label_new(drawn_.labels, 1, pf_line_get_y2(drawn_.lines, line), "high");
        pf_label_set_text(drawn_.labels, label, "low");
        pf_linefill_new(drawn_.fills, line, line);
        if (drawn_.labels.alive(label.id) && drawn_.lines.order().size() > 5) pf_line_delete(drawn_.lines, line);
        pf_linefills_follow(drawn_.fills, drawn_.lines);
    }
    void snapshot_script_state() override { kept_.emplace(Drawn{drawn_}); }
    void restore_script_state() override { drawn_ = kept_ ? *kept_ : Drawn{}; }
    void save_drawings(pineforge::save::Writer& out) const {
        pineforge::save::write(out, drawn_.lines);
        pineforge::save::write(out, drawn_.boxes);
        pineforge::save::write(out, drawn_.labels);
        pineforge::save::write(out, drawn_.fills);
    }
    void load_drawings(pineforge::save::Reader& in) {
        pineforge::save::read(in, drawn_.lines);
        pineforge::save::read(in, drawn_.boxes);
        pineforge::save::read(in, drawn_.labels);
        pineforge::save::read(in, drawn_.fills);
    }
    bool take(const std::string& key, const std::string& value) {
        return write_input(key, settings::validate(length_, value));
    }
    std::string told() const {
        return settings::describe(length_, settings::number(get_input_int("Length", 3)))
            + settings::number(1.5) + settings::number(true);
    }

private:
    settings::Setting length_{"Length", "int", "3"};
    pineforge::Series<double> closes_{50};
    Drawn drawn_;
    std::optional<Drawn> kept_;
};

void save_drawings(const Strategy& strategy, pineforge::save::Writer& out) { strategy.save_drawings(out); }
void load_drawings(Strategy& strategy, pineforge::save::Reader& in) { strategy.load_drawings(in); }

extern "C" {
void* strategy_create(const char*) { return new Strategy; }
void strategy_free(void* s) { delete static_cast<Strategy*>(s); }
void strategy_set_input(void* s, const char* key, const char* value) {
    static_cast<Strategy*>(s)->set_input(key, value);
}
void strategy_set_magnifier_volume_weighted(void* s, int on) {
    static_cast<Strategy*>(s)->set_magnifier_volume_weighted(on != 0);
}
int strategy_set_input_checked(void* s, const char* key, const char* value, char* error, std::size_t capacity) {
    return settings::boundary(error, capacity, [&] {
        settings::require(static_cast<Strategy*>(s)->take(key, value), "input was not installed");
    });
}
int strategy_get_effective_settings(void* s, char* json, std::size_t capacity, std::size_t* required,
                                    char* error, std::size_t error_capacity) {
    return settings::boundary(error, error_capacity, [&] {
        settings::receipt(static_cast<Strategy*>(s)->told(), json, capacity, required);
    });
}
}
'''

LIBRARY = re.compile(
    r'\bSettingEdits\b|::~(?:PineStrategyHost|PineExecutionAdapter|PineScheduler)\('
    r'|::(?:write_input|write_setting|assign_setting|set_magnifier_volume_weighted)\b'
    r'|\bPineStrategyHost::(?:set_realtime_tail|set_probe_suppress_tail_logic)\('
    r'|\bchecked_settings::(?:copy_error|parse_integer|integer|real|validate|quote|describe|describe_receipt'
    r'|receipt|visit_quoted|visit_description)\b'
    r'|\bchecked_settings::number(?:\[abi:\w+\])?\((?:double|bool)\)'
    r'|\bpine_log_(?:info|warning|error)\b'
    r'|\bWindowValues<double\b|\b(?:ScratchFile|ScratchRun|ReadThroughCache)::'
    # Of a drawing: all but the quick answers of an arena and the calls that only hand on to one.
    r'|\bDrawingArena<pineforge::\w+>::(?!alive\(|order\()'
    r'|\b(?:LegacyDrawingRecords|StandingDrawingRecords|DrawingRecordStore|DrawingPages|BoundDrawingState|DrawingSlot)'
    r'<[^<>]*>::(?!Pins\b|table\(|holds_only_standing\()'
    r'|\bDrawing(?:File|LabelSource|BuiltinAccess)::|\bDrawingsKind<'
    r'|\bpf_(?:line|box|label)_(?!delete\()|\bpf_linefill(?:s_follow|_get_line)')
UNREAD = ('pineforge/order_machine.hpp', 'pineforge/order_money.hpp', 'pineforge/detail/scratch_store.hpp',
          'pineforge/detail/id_pair_store.hpp', '/iostream', '/sstream', '/iomanip')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', required=True)
    parser.add_argument('--nm', default='nm')
    parser.add_argument('--include', action='append', required=True)
    args = parser.parse_args()
    compiler = [args.compiler, '-std=c++17', '-O0', '-ffp-contract=off', '-fPIC', *(f'-I{path}' for path in args.include)]
    with tempfile.TemporaryDirectory(prefix='pineforge-strategy-object-') as folder:
        source, made = Path(folder, 'strategy.cpp'), Path(folder, 'strategy.o')
        source.write_text(STRATEGY, encoding='utf-8')
        subprocess.run([*compiler, '-c', source, '-o', made], check=True)
        rows = subprocess.run([args.nm, '-C', made], check=True, capture_output=True, text=True).stdout.splitlines()
        read = subprocess.run([*compiler, '-M', source], check=True, capture_output=True, text=True).stdout.split()
    functions = [row.split(maxsplit=2)[2] for row in rows if re.match(r'[0-9a-f]+ [TtWw] ', row)]
    again = [name for name in functions if LIBRARY.search(name)]
    print(f'the object holds {len(functions)} functions, {len(again)} of them belong to the library; '
          f'the strategy reads {sum("pineforge/" in path for path in read)} headers of the engine')
    unread = [header for header in UNREAD if any(path.endswith(header) for path in read)]
    for name in again[:20]:
        print(f'FAIL: compiled again for every strategy: {name[:200]}')
    for header in unread:
        print(f'FAIL: read again for every strategy: {header}')
    if not any(name.startswith('strategy_create') for name in functions) or not read:
        print('NOT COMPARED: the object file or the list of headers says nothing')
        return 1
    return 1 if again or unread else 0


if __name__ == '__main__':
    sys.exit(main())
