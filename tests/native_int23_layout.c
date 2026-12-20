/* Only this file uses the frozen headers from db98990c. */
#include <pineforge/native_c_api.h>

#include <stddef.h>

_Static_assert(sizeof(pf_native_callbacks_v1) == 168,
               "the callback table size in the frozen headers changed");

int int23_decision_layout(size_t size, size_t interval_offset) {
    return size == sizeof(pf_native_decision_v1)
        && interval_offset == offsetof(pf_native_decision_v1, has_script_interval);
}
