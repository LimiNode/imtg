#include "controls.hpp"
#include "checked.hpp"

#include <openssl/crypto.h>
#include <openssl/hmac.h>

#include <charconv>
#include <string>

namespace counter {
namespace {

constexpr char route[] = "counter.v1";
const imtg::Error invalid{imtg::ErrorCode::InvalidArgument, "invalid counter control"};

bool number(std::string_view text, std::uint64_t& value)
{
    if (text.empty() || text.front() == '0') return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

} // namespace

imtg::Result<std::string> encode(Control control)
{
    return std::to_string(control.owner.value) + ":" + std::to_string(control.revision)
        + static_cast<char>(control.operation);
}

imtg::Result<Control> decode(std::string_view bytes)
{
    const auto sep = bytes.find(':');
    Control control{};
    if (sep == bytes.npos || sep + 2 >= bytes.size() ||
        !number(bytes.substr(0, sep), control.owner.value) || control.owner.value >= (1ULL << 52) ||
        !number(bytes.substr(sep + 1, bytes.size() - sep - 2), control.revision) ||
        std::string_view("idrmlh").find(bytes.back()) == bytes.npos) return invalid;
    control.operation = static_cast<Operation>(bytes.back());
    return control;
}

imtg::ActionHandle<Control> bind_controls(imtg::ActionRegistry& registry)
{
    return example::checked(registry.register_action<Control>({route}, {1, encode, decode},
        [](imtg::ActionContext& ctx, const Control& control) {
            return ctx.dispatch({route, example::checked(encode(control))});
        }));
}

Tokens::Tokens(imtg::BotId bot, std::string_view hex) : m_bot(bot)
{
    example::require(hex.size() == m_key.size() * 2 &&
        hex.find_first_not_of("0123456789abcdefABCDEF") == hex.npos &&
        hex.find_first_not_of('0') != hex.npos);
    for (std::size_t i = 0; i < m_key.size(); ++i) {
        const auto* start = hex.data() + 2 * i;
        const auto part = std::from_chars(start, start + 2, m_key[i], 16);
        example::require(part.ec == std::errc{} && part.ptr == start + 2);
    }
}

Tokens::~Tokens()
{
    OPENSSL_cleanse(m_key.data(), m_key.size());
}

imtg::Result<std::string> Tokens::encode(const imtg::DecodedAction& action) const
{
    if (action.action_id.value != route || action.payload_version != 1
        || action.expires_at || !counter::decode(action.payload)) return invalid;
    // At most 38 ASCII payload bytes plus '.' and 24 Base64 bytes. Sign
    // the bot and versioned route as well as actor, revision and operation.
    const std::string input = std::string(route) + ":1:" + std::to_string(m_bot.value)
        + ":" + action.payload;
    unsigned char mac[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    example::require(HMAC(EVP_sha256(), m_key.data(), static_cast<int>(m_key.size()),
        reinterpret_cast<const unsigned char*>(input.data()), input.size(), mac, &length)
        && length == 32);
    unsigned char tag[25];
    example::require(EVP_EncodeBlock(tag, mac, 18) == 24);
    return action.payload + "." + reinterpret_cast<const char*>(tag);
}

imtg::Result<imtg::DecodedAction> Tokens::decode(std::string_view token) const
{
    if (token.size() <= 25 || token.size() > 64 || token[token.size() - 25] != '.') return invalid;
    imtg::DecodedAction action{{route}, 1, std::string(token.substr(0, token.size() - 25)), {}};
    const auto expected = encode(action);
    if (!expected || expected.value().size() != token.size()
        || CRYPTO_memcmp(token.data(), expected.value().data(), token.size()) != 0) return invalid;
    return action;
}

} // namespace counter
