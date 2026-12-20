#ifndef IMTG_TELEGRAM_TRANSPORT_GUARDIAN_CODEC_HPP
#define IMTG_TELEGRAM_TRANSPORT_GUARDIAN_CODEC_HPP

// Private leaf: included only after the transport umbrella by the two codec units.

#include <nlohmann/json_fwd.hpp>

namespace imtg::telegram_transport::detail {

struct EncodedRequest {
    std::string_view method;
    ChatId chat;
    std::optional<std::int64_t> message;
    std::vector<std::pair<std::string, std::string>> fields;
};

EncodedRequest encode(const telegram::data::Request& request, const TelegramBotApiConfig& config);
void decode_read(const telegram::data::Request& request, const nlohmann::json& payload,
                 std::string_view bot_prefix, TelegramResult& result);

} // namespace imtg::telegram_transport::detail

#endif
