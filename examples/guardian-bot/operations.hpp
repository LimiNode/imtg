#ifndef IMTG_GUARDIAN_OPERATIONS_HPP
#define IMTG_GUARDIAN_OPERATIONS_HPP

#include "Configuration.hpp"

#include <cstdint>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace guardian {

/// \brief Inspects or reconciles one existing scope on a stopped deployment.
/// \details Requires OS-authorized access. Does not initialize networking or signing.
/// \return False on invalid input, stale evidence or unconfirmed storage outcomes.
bool offline(const std::vector<std::string_view>& args, const Lookup& lookup,
             std::int64_t now, std::ostream& output);

} // namespace guardian

#endif
