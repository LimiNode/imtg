#ifndef IMTG_COUNTER_CONTROLS_HPP
#define IMTG_COUNTER_CONTROLS_HPP

#include <imtg/actions.hpp>
#include <imtg/storage.hpp>

#include <array>
#include <string_view>

namespace counter {

enum class Operation : char {
    Up = 'i', Down = 'd', Reset = 'r', Menu = 'm', Language = 'l', Home = 'h'
};

struct Control {
    imtg::UserId owner;
    imtg::StorageRevision revision;
    Operation operation;
};

imtg::Result<std::string> encode(Control control);
imtg::Result<Control> decode(std::string_view bytes);
imtg::ActionHandle<Control> bind_controls(imtg::ActionRegistry& registry);

// One immutable, versioned route. Numeric chat == user for this private bot.
// The receiving handler also compares the *confirmed* physical message ID.
class Tokens final : public imtg::ITokenCodec {
public:
    Tokens(imtg::BotId bot, std::string_view key_hex);
    ~Tokens() override;
    Tokens(const Tokens&) = delete;
    Tokens& operator=(const Tokens&) = delete;

    imtg::Result<std::string> encode(const imtg::DecodedAction& action) const override;
    imtg::Result<imtg::DecodedAction> decode(std::string_view token) const override;

private:
    imtg::BotId m_bot;
    std::array<unsigned char, 32> m_key{};
};

} // namespace counter

#endif
