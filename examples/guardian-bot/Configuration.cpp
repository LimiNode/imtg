#include "Configuration.hpp"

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

std::optional<imtg::UserId> numeric_user(std::string_view text)
{
    imtg::UserId id;
    if (!decimal(text, id.value) || !id.value || id.value > largest_id) {
        return {};
    }
    return id;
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
    return result;
}

} // namespace guardian
