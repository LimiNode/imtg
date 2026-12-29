#ifndef IMTG_ECHO_REPLY_HPP
#define IMTG_ECHO_REPLY_HPP

#include "bot.hpp"

namespace echo {

inline example::UpdateDecision reply(const example::Settings& config, example::net::TelegramBotApi& api,
                                     const example::data::Update& update)
{
    using example::UpdateDecision;
    const auto* message = std::get_if<example::data::Message>(&update.payload);
    if (!message || !message->from || !config.accepts(message->chat, *message->from)
        || message->text.empty()) return UpdateDecision::Committed;

    const auto& text = message->text;
    const auto response = api.send_message(message->chat.id, text == "/start"
        ? "Send some text and I will echo it." : text);
    // A lost send is not permission to send again. Stop before advancing the prefix.
    return response.succeeded() ? UpdateDecision::Committed : UpdateDecision::Blocked;
}

} // namespace echo

#endif
