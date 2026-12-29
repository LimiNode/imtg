#ifndef IMTG_EXAMPLES_BOT_HPP
#define IMTG_EXAMPLES_BOT_HPP

#include <imtg/telegram_transport.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace example {

namespace data = imtg::telegram::data;
namespace net = imtg::telegram_transport;
using net::UpdateDecision;

// A dedicated test bot and up to sixteen explicitly consenting private accounts.
struct Settings {
    imtg::BotId bot;
    std::string token;
    std::vector<imtg::UserId> users;

    bool accepts(const data::Chat& chat, const data::User& user) const;
};

std::optional<Settings> settings(bool sending = true);
bool identify(net::TelegramBotApi& api, imtg::BotId expected, bool polling);
bool stopping() noexcept;
void wait_for(std::chrono::milliseconds delay);

// Only an explicit rejection or proof the request never started permits a
// retry. The Bot API classifies ambiguous transport failures separately.
inline std::optional<std::chrono::seconds> retry_delay(const net::TelegramResult& response,
                                                        std::uint32_t attempt)
{
    using net::TelegramOutcome;
    switch (response.outcome) {
    case TelegramOutcome::RateLimited:
    case TelegramOutcome::TransportFailure:
    case TelegramOutcome::Timeout:
    case TelegramOutcome::Cancelled: {
        const auto backoff = 1U << (attempt < 6 ? attempt : 6);
        const auto minimum = response.retry_after_seconds.value_or(0);
        return std::chrono::seconds(minimum > backoff ? minimum : backoff);
    }
    default: return {};
    }
}

// Own Kurlyk once per executable; declare before the API and all callers.
struct Network {
    Network();
    ~Network();
    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;
};

} // namespace example

#endif
