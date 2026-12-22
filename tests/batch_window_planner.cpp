// SPDX-License-Identifier: Apache-2.0
// A planner with one wrong count: it trims a row and still counts every row as fed.
#include <pineforge/selected_window_plan.h>

extern "C" uint32_t pf_selected_plan_version(void) { return 1; }

extern "C" int pf_plan_selected_primary_v1(const pf_selected_plan_request_v1*, const pf_bar_t*,
                                           uint64_t count, pf_selected_plan_result_v1* out) {
    *out = {};
    out->struct_size = sizeof *out;
    out->version = 1;
    out->bound = -1;
    out->trim_index = 1;
    out->supplied_input_bars = out->fed_input_bars = out->window_input_bars = count;
    out->supplied_script_bars = out->fed_script_bars = out->window_script_bars = 1;
    return 0;
}
