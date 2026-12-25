#include <pineforge/log.hpp>

#include <iostream>

namespace pineforge {

void pine_log_info(const std::string& msg) { std::cerr << "[INFO] " << msg << "\n"; }
void pine_log_warning(const std::string& msg) { std::cerr << "[WARN] " << msg << "\n"; }
void pine_log_error(const std::string& msg) { std::cerr << "[ERROR] " << msg << "\n"; }

} // namespace pineforge
