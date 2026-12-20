#ifndef IMTG_GUARDIAN_CONFIGURATION_HPP
#define IMTG_GUARDIAN_CONFIGURATION_HPP

#include <imtg/moderation.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace guardian {

struct Configuration {
    std::string token;
    imtg::moderation::SigningKey key{};
    std::string database;
    imtg::moderation::ModerationPolicyRecord initial;
};

using Lookup = std::function<const char*(const char*)>;
std::optional<Configuration> configuration(const Lookup& lookup);
std::optional<imtg::UserId> numeric_user(std::string_view text);

} // namespace guardian

#endif
