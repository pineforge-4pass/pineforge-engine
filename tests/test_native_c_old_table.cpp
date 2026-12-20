// A callback table built against a 1.x header carries version 1. Since 2.0.0
// strategy_native_host_create_v1 refuses it with errno EPROTO instead of
// running a host whose callbacks have another layout.
#include <pineforge/native_c_api.h>

#include <cerrno>
#include <cstdio>

int main() {
    pf_native_callbacks_v1 table{};
    table.struct_size = sizeof(table);
    table.version = 1;
    errno = 0;
    const pf_strategy_t host = strategy_native_host_create_v1(&table);
    const int error = errno;
    int failures = 0;
    if (host) {
        std::fprintf(stderr, "FAIL a version 1 callback table was accepted\n");
        strategy_native_host_free(host);
        ++failures;
    }
    if (error != EPROTO) {
        std::fprintf(stderr, "FAIL errno %d after the refusal, expected EPROTO (%d)\n", error, EPROTO);
        ++failures;
    }
    if (failures == 0) std::printf("test_native_c_old_table: a 1.x callback table is refused with EPROTO\n");
    return failures == 0 ? 0 : 1;
}
