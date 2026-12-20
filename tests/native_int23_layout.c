/* Compile only this witness against the frozen INT23 header closure. */
#include <pineforge/native_c_api.h>

#include <stddef.h>

_Static_assert(sizeof(pf_native_callbacks_v1) == 168,
               "the INT23 callback table fixture changed");

int int23_decision_layout(size_t size, size_t interval_offset) {
    return size == sizeof(pf_native_decision_v1)
        && interval_offset == offsetof(pf_native_decision_v1, has_script_interval);
}
