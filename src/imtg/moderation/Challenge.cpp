#include <imtg/moderation.hpp>

#include "detail/Puzzle.hpp"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <climits>
#include <random>
#include <stdexcept>
#include <utility>

namespace imtg::moderation {
namespace {

constexpr char hex_digits[] = "0123456789abcdef";

void append_byte(std::string& value, unsigned byte)
{
    value.push_back(hex_digits[(byte >> 4) & 15]);
    value.push_back(hex_digits[byte & 15]);
}

using Words = std::array<std::array<const char*, 9>, 4>;
// The first three glyphs form the word. Precomposed NFC scalars only.
constexpr Words english{{
    {"C", "A", "T", "S", "N", "E", "R", "H", "P"},
    {"D", "O", "G", "F", "R", "K", "A", "S", "M"},
    {"S", "U", "N", "C", "E", "D", "H", "T", "V"},
    {"B", "O", "X", "L", "T", "P", "I", "U", "K"}
}};
constexpr Words russian{{
    {"К", "О", "Т", "М", "А", "Р", "С", "В", "Н"},
    {"Д", "О", "М", "Ж", "Л", "К", "А", "У", "Б"},
    {"Л", "Е", "С", "Я", "Т", "Б", "П", "М", "Р"},
    {"М", "И", "Р", "Ф", "К", "Ж", "Н", "С", "Т"}
}};

SequenceChallenge ordered_digits()
{
    return {ChallengeType::Digits, {"1", "2", "3", "4"}, {"1", "2", "3", "4", "5", "6"}};
}

SequenceChallenge ordered_word(Locale locale, std::size_t index)
{
    const auto& row = (locale == Locale::Russian ? russian : english).at(index);
    return {ChallengeType::Word, {row.begin(), row.begin() + 3}, {row.begin(), row.end()}};
}

std::string token(const SigningKey& key, const NewcomerChallengeRecord& record, unsigned position)
{
    std::string result = "G1" + record.id;
    append_byte(result, record.puzzle.generation >> 8);
    append_byte(result, record.puzzle.generation);
    append_byte(result, position);
    // Canonical decimal numeric fields with explicit separators and a domain tag.
    const std::string input = "imtg.guardian.callback:" + result + ":"
        + std::to_string(record.policy.scope.bot.value) + ":"
        + std::to_string(record.policy.scope.chat.value) + ":"
        + std::to_string(record.user.value) + ":"
        + std::to_string(record.message_chat_id.value) + ":"
        + std::to_string(record.message_id) + ":" + std::to_string(record.expires_at);
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int length{};
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest, &length)
        || length != 32) {
        return {};
    }
    for (unsigned index = 0; index < 16; ++index) {
        append_byte(result, digest[index]);
    }
    return result;
}

} // namespace

namespace detail {

std::string Entropy::id() const
{
    std::string value;
    for (std::size_t index = 0; index < 12; ++index) {
        append_byte(value, bytes[index]);
    }
    return value;
}

std::uint32_t Entropy::seed() const
{
    std::uint32_t result{};
    for (std::size_t index = 12; index < bytes.size(); ++index) {
        result = (result << 8) | bytes[index];
    }
    return result;
}

bool valid_id(std::string_view id) noexcept
{
    return id.size() == 24 && id.find_first_not_of(hex_digits) == std::string_view::npos;
}

void rearrange(SequenceChallenge& puzzle, std::uint32_t seed)
{
    const auto before = puzzle.permutation;
    auto& order = puzzle.permutation;
    std::mt19937 engine(seed);
    std::shuffle(order.begin(), order.end(), engine);
    if (order.size() > 1 && order == before) {
        std::swap(order[0], order[1]);
    }
}

SequenceChallenge generate(Presets presets, Locale locale, std::uint32_t seed)
{
    const bool word = presets == Presets::Word || (presets == Presets::Both && (seed & 1U));
    auto result = word ? ordered_word(locale, (seed >> 1) % english.size()) : ordered_digits();
    rearrange(result, seed);
    return result;
}

bool valid_puzzle(const SequenceChallenge& puzzle, Locale locale)
{
    if (puzzle.generation == 0 || puzzle.progress > puzzle.expected_sequence.size()) {
        return false;
    }
    for (std::size_t index = 0; index < english.size(); ++index) {
        const auto candidate = puzzle.type == ChallengeType::Word
            ? ordered_word(locale, index) : ordered_digits();
        if (puzzle.expected_sequence == candidate.expected_sequence
            && std::is_permutation(candidate.permutation.begin(), candidate.permutation.end(),
                                   puzzle.permutation.begin(), puzzle.permutation.end())) {
            return true;
        }
    }
    return false;
}

} // namespace detail

bool SystemRandomSource::fill(std::uint8_t* bytes, std::size_t count) noexcept
{
    return bytes && count > 0 && count <= INT_MAX
        && RAND_bytes(bytes, static_cast<int>(count)) == 1;
}

ChallengeRenderer::ChallengeRenderer(const SigningKey& key) : m_key(key)
{
    if (std::all_of(key.begin(), key.end(), [](std::uint8_t byte) { return byte == 0; })) {
        throw std::invalid_argument("missing guardian signing key");
    }
}

ChallengeRenderer::~ChallengeRenderer()
{
    OPENSSL_cleanse(m_key.data(), m_key.size());
}

std::string ChallengeRenderer::prompt(const NewcomerChallengeRecord& record) const
{
    std::string text = record.policy.locale == Locale::Russian
        ? "Нажимайте по порядку: " : "Press in order: ";
    for (const auto& glyph : record.puzzle.expected_sequence) {
        text += glyph;
        text += ' ';
    }
    text += "(" + std::to_string(record.puzzle.progress) + "/"
        + std::to_string(record.puzzle.expected_sequence.size()) + ")";
    if (record.source == SourceKind::PostJoin) {
        text += " [ID " + std::to_string(record.user.value) + "]";
    }
    return text;
}

Result<telegram::data::InlineKeyboardMarkup> ChallengeRenderer::keyboard(
    const NewcomerChallengeRecord& record) const
{
    if (!detail::valid_id(record.id) || record.message_id <= 0
        || !detail::valid_puzzle(record.puzzle, record.policy.locale)) {
        return Error{ErrorCode::InvalidArgument, "invalid challenge keyboard"};
    }
    telegram::data::InlineKeyboardMarkup result;
    for (unsigned index = 0; index < record.puzzle.permutation.size(); ++index) {
        if (index % 3 == 0) {
            result.inline_keyboard.emplace_back();
        }
        auto data = token(m_key, record, index);
        if (data.size() != 64) {
            return Error{ErrorCode::InvalidState, "challenge signing failed"};
        }
        result.inline_keyboard.back().push_back({record.puzzle.permutation[index], std::move(data)});
    }
    return result;
}

std::optional<std::size_t> ChallengeRenderer::choice(
    const NewcomerChallengeRecord& record, std::string_view data) const
{
    if (data.size() != 64 || data[30] != '0' || data[31] < '0' || data[31] > '8'
        || record.message_id <= 0 || !detail::valid_id(record.id)) {
        return {};
    }
    const auto index = static_cast<unsigned>(data[31] - '0');
    if (index >= record.puzzle.permutation.size()) {
        return {};
    }
    const auto expected = token(m_key, record, index);
    if (expected.size() != data.size()
        || CRYPTO_memcmp(data.data(), expected.data(), data.size()) != 0) {
        return {};
    }
    return index;
}

} // namespace imtg::moderation
