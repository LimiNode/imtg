#ifndef IMTG_GUARDIAN_CONFIGURATION_HPP
#define IMTG_GUARDIAN_CONFIGURATION_HPP

#include <imtg/moderation.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace guardian {

/// \brief One explicit, first-poll-only exception for an observed barrier.
struct SkipPermit {
    imtg::BotId bot;
    imtg::ChatId chat;
    imtg::UserId actor;
    std::int64_t update{};
    std::uint64_t evidence{};
};

/// \brief Process ceiling; chat commands cannot elevate the approved trial level.
enum class Trial { Connection, Observe, Enforce };

/// \brief Private process settings. Only a new scope consumes the initial policy.
struct Configuration {
    Trial trial = Trial::Connection;
    imtg::UserId operator_id; ///< Human administrator able to intervene manually.
    bool metrics = false;
    std::string token;
    imtg::moderation::SigningKey key{};
    std::string database;
    imtg::moderation::ModerationPolicyRecord initial;
    std::optional<SkipPermit> skip;
    std::optional<std::uint64_t> mdbx_max_bytes; ///< Explicit map ceiling; never a resize request.
};

using Lookup = std::function<const char*(const char*)>;
const char* operation(imtg::moderation::Operation kind);
std::optional<Configuration> configuration(const Lookup& lookup);
std::optional<imtg::UserId> numeric_user(std::string_view text);
/// \brief Matches a scoped skip request to the operator assigned by the trusted launcher.
std::optional<SkipPermit> skip_permit(const std::vector<std::string_view>& args, const Lookup& lookup);

} // namespace guardian

#endif
