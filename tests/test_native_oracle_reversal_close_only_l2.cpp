// Exact native-route twin of the L0 close-only reversal-family oracle.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_native_host.hpp>
#include "oracle_fixture_accessors.hpp"

namespace pineforge::source {
class ReversalHost : public OraclePineNativeHost {
public:
    ReversalHost() { set_syminfo_metadata("qty_step", 1.0 / 95.0); }
};
} // namespace pineforge::source

#define PineStrategyHost ReversalHost
#define signed_position_size oracle_script_position_size
#include "oracle_fixture_config_shim.hpp"
#include "oracle/test_oracle_reversal_close_only.cpp"
#undef signed_position_size
#undef PineStrategyHost
