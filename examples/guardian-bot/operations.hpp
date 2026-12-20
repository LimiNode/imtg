#ifndef IMTG_GUARDIAN_OPERATIONS_HPP
#define IMTG_GUARDIAN_OPERATIONS_HPP

#include "Configuration.hpp"

#include <cstdint>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace guardian {

// Local maintenance on a stopped deployment. No networking or signing configuration.
bool offline(const std::vector<std::string_view>& args, const Lookup& lookup,
             std::int64_t now, std::ostream& output);

} // namespace guardian

#endif
