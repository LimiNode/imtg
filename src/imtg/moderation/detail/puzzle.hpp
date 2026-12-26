#ifndef IMTG_MODERATION_DETAIL_PUZZLE_HPP
#define IMTG_MODERATION_DETAIL_PUZZLE_HPP

// Private leaf; include the moderation umbrella first.
#include <array>

namespace imtg::moderation::detail {

struct Entropy {
    std::array<std::uint8_t, 16> bytes{};
    std::string id() const;
    std::uint32_t seed() const;
};

SequenceChallenge generate(Presets presets, Locale locale, std::uint32_t seed);
void rearrange(SequenceChallenge& puzzle, std::uint32_t seed);
bool valid_puzzle(const SequenceChallenge& puzzle, Locale locale);
bool valid_id(std::string_view id) noexcept;

} // namespace imtg::moderation::detail

#endif
