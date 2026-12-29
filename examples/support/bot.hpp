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

std::optional<Settings> settings();
bool identify(net::TelegramBotApi& api, imtg::BotId expected, bool polling);
bool stopping() noexcept;
void wait_for(std::chrono::milliseconds delay);

// Own Kurlyk once per executable; declare before the API and all callers.
struct Network {
    Network();
    ~Network();
    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;
};

} // namespace example

#endif
