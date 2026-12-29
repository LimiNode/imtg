#ifndef IMTG_GUARDIAN_OPERATIONS_HPP
#define IMTG_GUARDIAN_OPERATIONS_HPP

#include "configuration.hpp"
#include <imtg/storage/mdbx_storage.hpp>

#include <cstdint>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace guardian {

/// \brief Shares the Guardian schema between first creation and offline reopen.
/// \param path Private MDBX file. An existing file keeps its stored geometry.
/// \param maximum Optional map ceiling in bytes; must match on reopen.
/// \return Storage options ready for validation by the backend.
imtg::MdbxStorageConfig database_config(const std::string& path,
                                        std::optional<std::uint64_t> maximum = {});

/// \brief Only a fresh trial file may acquire a bot/chat/level binding.
bool check_trial_store(imtg::IStorageBackend& backend, const Configuration& config, bool fresh);

/// \brief Inspects or reconciles one existing scope on a stopped deployment.
/// \details Requires OS-authorized access. Does not initialize networking or signing.
/// \return False on invalid input, stale evidence or unconfirmed storage outcomes.
bool offline(const std::vector<std::string_view>& args, const Lookup& lookup,
             std::int64_t now, std::ostream& output);

} // namespace guardian

#endif
