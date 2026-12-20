// Exact native-route twin of the L0 POOC immediate oracle.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_native_host.hpp>
#include "oracle_fixture_accessors.hpp"

namespace pineforge::source {
class RepeatedCloseHost : public OraclePineNativeHost {
public:
    using OraclePineNativeHost::strategy_close;
    // Both visits to the same written close supply the same site.
    void strategy_close(const std::string& id, const std::string& comment, double qty,
                        double percent, bool immediately) {
        OraclePineNativeHost::strategy_close(id, comment, qty, percent, immediately, 1);
    }
};
} // namespace pineforge::source

#define PineStrategyHost RepeatedCloseHost
#define signed_position_size oracle_script_position_size
#include "oracle_fixture_config_shim.hpp"
#include "oracle/test_oracle_pooc_immediate.cpp"
#undef signed_position_size
#undef PineStrategyHost
