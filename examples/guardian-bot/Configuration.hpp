#ifndef IMTG_GUARDIAN_CONFIGURATION_HPP
#define IMTG_GUARDIAN_CONFIGURATION_HPP

#include <imtg/moderation.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace guardian {

struct SkipPermit {
    imtg::BotId bot;
    imtg::UserId actor;
    std::int64_t update{};
    std::uint64_t evidence{};
};

struct Configuration {
    std::string token;
    imtg::moderation::SigningKey key{};
    std::string database;
    imtg::moderation::ModerationPolicyRecord initial;
    std::optional<SkipPermit> skip;
};

using Lookup = std::function<const char*(const char*)>;
std::optional<Configuration> configuration(const Lookup& lookup);
std::optional<imtg::UserId> numeric_user(std::string_view text);
std::optional<SkipPermit> skip_permit(const std::vector<std::string_view>& args, const Lookup& lookup);

} // namespace guardian

#endif
