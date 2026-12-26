#ifndef IMTG_MODERATION_CHALLENGE_HPP
#define IMTG_MODERATION_CHALLENGE_HPP

/// \file imtg/moderation/challenge.hpp
/// \brief Standalone deterministic rendering and authenticated choices for imtg::moderation.

#include "records.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace imtg::moderation {

/// \brief Injectable entropy boundary; production implementations must be cryptographically secure.
class IRandomSource {
public:
    virtual ~IRandomSource() = default;
    /// \brief Fills a bounded byte buffer before entering storage.
    /// \param bytes Writable destination for the duration of this call.
    /// \param count Requested bytes.
    /// \return True only if the entire buffer is initialized.
    virtual bool fill(std::uint8_t* bytes, std::size_t count) noexcept = 0;
};

/// \brief Thread-safe production random source backed by OpenSSL RAND_bytes.
class SystemRandomSource final : public IRandomSource {
public:
    /// \copydoc IRandomSource::fill
    bool fill(std::uint8_t* bytes, std::size_t count) noexcept override;
};

/// \brief Independent 256-bit secret shared by workers and retained across restarts.
using SigningKey = std::array<std::uint8_t, 32>;

/// \brief Immutable, thread-safe renderer. Never draws entropy or changes a challenge.
class ChallengeRenderer {
public:
    /// \brief Reserved authenticated action outside both preset alphabets.
    static constexpr std::size_t reset_position = 9;
    /// \brief Retains an owned signing key for the renderer lifetime.
    /// \param key Application-supplied secret, not the Telegram bot token.
    /// \throws std::invalid_argument if the key is all zeros.
    explicit ChallengeRenderer(const SigningKey& key);
    ~ChallengeRenderer();
    ChallengeRenderer(const ChallengeRenderer&) = delete;
    ChallengeRenderer& operator=(const ChallengeRenderer&) = delete;

    /// \brief Formats the goal and progress in the frozen locale.
    /// \param record Authoritative challenge.
    /// \return UTF-8 prompt without any secret.
    [[nodiscard]] std::string prompt(const NewcomerChallengeRecord& record) const;

    /// \brief Builds the keyboard for a confirmed physical message.
    /// \param record Current challenge with persisted permutation.
    /// \return Ordered signed button rows or a fail-closed error.
    [[nodiscard]] Result<telegram::data::InlineKeyboardMarkup> keyboard(
        const NewcomerChallengeRecord& record) const;

    /// \brief Authenticates a token against an authoritative record.
    /// \param record Stored bot, chat, user, message, delivery bound, interval and generation.
    /// \param token Untrusted callback data.
    /// \return Valid glyph index, reset_position or absence. The service checks actor, time and state.
    [[nodiscard]] std::optional<std::size_t> choice(
        const NewcomerChallengeRecord& record, std::string_view token) const;

private:
    SigningKey m_key;
};

} // namespace imtg::moderation

#endif
