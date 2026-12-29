#include "configuration.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>

namespace guardian {
namespace {

template<typename T>
bool decimal(std::string_view input, T& value)
{
    if (input.empty()) {
        return false;
    }
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size();
}

constexpr std::int64_t largest_id = (std::int64_t{1} << 52) - 1;

} // namespace

const char* operation(imtg::moderation::Operation kind)
{
    using imtg::moderation::Operation;
    switch (kind) {
    case Operation::Send: return "send";
    case Operation::Edit: return "edit";
    case Operation::Answer: return "answer";
    case Operation::Approve: return "approve";
    case Operation::Decline: return "decline";
    case Operation::Restrict: return "restrict";
    case Operation::Restore: return "restore";
    case Operation::Ban: return "ban";
    case Operation::Unban: return "unban";
    case Operation::Delete: return "delete";
    }
    return "invalid";
}

std::optional<imtg::UserId> numeric_user(std::string_view text)
{
    imtg::UserId id;
    if (!decimal(text, id.value) || !id.value || id.value > largest_id) {
        return {};
    }
    return id;
}

std::optional<SkipPermit> skip_permit(const std::vector<std::string_view>& args, const Lookup& lookup)
{
    if (args.size() != 6 || args[0] != "skip-blocked") return {};
    const auto* chat = lookup("GUARDIAN_CHAT_ID");
    if (!chat || args[2] != chat) return {};
    const auto* allowed = lookup("GUARDIAN_OPERATOR_ID");
    const auto bot = numeric_user(args[1]);
    const auto actor = numeric_user(args[4]);
    SkipPermit permit;
    if (!bot || !decimal(args[2], permit.chat.value) || permit.chat.value >= 0 || permit.chat.value < -largest_id
        || !decimal(args[3], permit.update) || permit.update <= 0
        || !actor || !allowed || args[4] != allowed || !decimal(args[5], permit.evidence) || !permit.evidence) {
        return {};
    }
    permit.bot = {bot->value};
    permit.actor = *actor;
    return permit;
}

std::optional<Configuration> configuration(const Lookup& lookup)
{
    namespace mod = imtg::moderation;
    auto read = [&lookup](const char* name, const char* fallback = "") -> std::string_view {
        const auto* value = lookup(name);
        return value ? value : fallback;
    };
    Configuration result;
    result.token = read("GUARDIAN_BOT_TOKEN");
    result.database = read("GUARDIAN_DATABASE");
    const auto expected = numeric_user(read("GUARDIAN_BOT_ID"));
    const auto actor = numeric_user(read("GUARDIAN_OPERATOR_ID"));
    if (!expected || !actor || *expected == *actor
        || result.token.substr(0, result.token.find(':')) != std::to_string(expected->value)) return {};
    result.initial.scope.bot = {expected->value};
    result.operator_id = *actor;
    const auto trial = read("GUARDIAN_TRIAL", "L0");
    if (trial == "L1") result.trial = Trial::Observe;
    else if (trial == "L2") result.trial = Trial::Enforce;
    else if (trial != "L0") return {};
    const auto metrics = read("GUARDIAN_METRICS", "off");
    if (metrics == "on") result.metrics = true;
    else if (metrics != "off") return {};
    if (const auto* setting = lookup("GUARDIAN_MDBX_MAX_MIB")) {
        constexpr std::uint64_t mib = 1024 * 1024;
        std::uint64_t maximum{};
        if (!decimal(setting, maximum) || maximum < 16
            || maximum > static_cast<std::uint64_t>(INTPTR_MAX) / mib) return {};
        result.mdbx_max_bytes = maximum * mib;
    }
    const auto encoded = read("GUARDIAN_SIGNING_KEY");
    auto& chat = result.initial.scope.chat.value;
    if (result.token.empty() || result.token.size() > 277 || encoded.size() != 64
        || result.database.empty() || !decimal(read("GUARDIAN_CHAT_ID"), chat)
        || chat >= 0 || chat < -largest_id) {
        return {};
    }
    for (std::size_t index = 0; index < result.key.size(); ++index) {
        const auto* first = encoded.data() + 2 * index;
        unsigned value{};
        auto parsed = std::from_chars(first, first + 2, value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != first + 2) {
            return {};
        }
        result.key[index] = static_cast<std::uint8_t>(value);
    }
    if (std::all_of(result.key.begin(), result.key.end(), [](auto byte) { return !byte; })) {
        return {};
    }
    const auto preset = read("GUARDIAN_PRESET", "digits");
    if (preset == "word") result.initial.enabled_challenge_types = mod::Presets::Word;
    else if (preset == "both") result.initial.enabled_challenge_types = mod::Presets::Both;
    else if (preset != "digits") return {};
    const auto mode = read("GUARDIAN_MODE", "both");
    if (mode == "request") result.initial.verification_mode = mod::VerificationMode::JoinRequest;
    else if (mode == "post") result.initial.verification_mode = mod::VerificationMode::PostJoin;
    else if (mode != "both") return {};
    const auto locale = read("GUARDIAN_LOCALE", "en");
    if (locale == "ru") result.initial.locale = mod::Locale::Russian;
    else if (locale != "en") return {};
    const auto overload = read("GUARDIAN_OVERLOAD", "observe");
    if (overload == "manual") result.initial.overload = mod::OverloadPolicy::ManualReview;
    else if (overload != "observe") return {};
    const auto reset = read("GUARDIAN_RESET", "off");
    if (reset == "on") result.initial.allow_reset = true;
    else if (reset != "off") return {};
    auto& deadline = result.initial.delivery_timeout;
    if (!decimal(read("GUARDIAN_DELIVERY_TIMEOUT", "30"), deadline)
        || deadline < 5 || deadline > 240) return {};
    return result;
}

} // namespace guardian
