#include "bot.hpp"

#include <kurlyk.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <string_view>
#include <thread>

namespace example {
namespace {

std::atomic_bool stop{false};
static_assert(std::atomic_bool::is_always_lock_free, "signal handler requires lock-free atomic");

void request_stop(int)
{
    stop.store(true, std::memory_order_relaxed);
}

bool numeric_id(std::string_view text, std::uint64_t& id)
{
    if (text.empty() || text.front() == '0') return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size()
        && id > 0 && id < (std::uint64_t{1} << 52);
}

} // namespace

bool Settings::accepts(const data::Chat& chat, const data::User& user) const
{
    return chat.type == data::ChatType::Private && !user.is_bot
        && chat.id.value == static_cast<std::int64_t>(user.id.value)
        && std::find(users.begin(), users.end(), user.id) != users.end();
}

std::optional<Settings> settings(bool sending)
{
    const char* bot = std::getenv("IMTG_TEST_BOT_ID");
    const char* list = std::getenv("IMTG_TEST_USERS");
    Settings config;
    if (!bot || !list || !numeric_id(bot, config.bot.value)) return {};
    if (sending) {
        const char* token = std::getenv("IMTG_TEST_BOT_TOKEN");
        if (!token) return {};
        config.token = token;
        const auto colon = config.token.find(':');
        if (colon == std::string::npos || colon + 1 == config.token.size()
            || config.token.size() > 277 || config.token.substr(0, colon) != bot) return {};
    }
    std::string_view users(list);
    for (;;) {
        const auto comma = users.find(',');
        imtg::UserId id;
        if (config.users.size() == 16 || !numeric_id(users.substr(0, comma), id.value)
            || id.value == config.bot.value) return {};
        config.users.push_back(id);
        if (comma == std::string_view::npos) break;
        users.remove_prefix(comma + 1);
    }
    return config;
}

bool identify(net::TelegramBotApi& api, imtg::BotId expected, bool polling)
{
    const auto identity = api.execute(data::GetMe{});
    if (!identity.me || identity.me->id.value != expected.value) return false;
    return !polling || api.execute(data::GetWebhookInfo{}).webhook_active == false;
}

Network::Network()
{
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    kurlyk::init(true);
}

Network::~Network()
{
    kurlyk::deinit();
}

bool stopping() noexcept
{
    return stop.load(std::memory_order_relaxed);
}

void wait_for(std::chrono::milliseconds delay)
{
    using namespace std::chrono;
    const auto end = steady_clock::now() + delay;
    while (!stopping() && steady_clock::now() < end) {
        std::this_thread::sleep_until((std::min)(end, steady_clock::now() + milliseconds(100)));
    }
}

} // namespace example
