#ifndef IMTG_GUARDIAN_APPLICATION_HPP
#define IMTG_GUARDIAN_APPLICATION_HPP

#include "configuration.hpp"

#include <imtg/telegram_transport.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace guardian {

namespace mod = imtg::moderation;
namespace data = imtg::telegram::data;
namespace transport = imtg::telegram_transport;
using transport::UpdateDecision;

/// \brief Verify the configured bot, polling mode, group and operators without consuming updates.
std::optional<data::User> check_scope(transport::TelegramBotApi& api, const Configuration& config);

/// \brief One configured scope. Storage revisions order overlapping keyed callbacks.
class Application {
public:
    Application(transport::TelegramBotApi& api, imtg::IClock& clock, imtg::IStorageBackend& backend,
                const data::User& identity, const Configuration& config, mod::IRandomSource& random);

    /// \brief Commits, retries, or blocks at missing durable replay evidence.
    UpdateDecision process(const data::Update& update);
    /// \brief Checks local expiry and optionally attempts bounded delivery on the coordinator.
    bool maintain(bool allow_delivery = true);
    /// \brief Consumes one permit; never infers an update ID from a polling offset.
    bool recover_poll(transport::LongPoller& poller, const transport::PollReport& report,
                      std::optional<SkipPermit>& permit);
    /// \brief Work and elapsed time observed by the coordinator, not a network SLA.
    struct Turn {
        std::size_t examined{};
        std::size_t expired{};
        unsigned http_starts{};
        std::chrono::milliseconds elapsed{};
    };
    const Turn& last_turn() const noexcept { return m_last_turn; }
    /// \brief Milliseconds spent in the last callback turn, not proof of an answer.
    std::int64_t last_answer_ms() const noexcept { return m_answer_ms.load(); }
    void stop() noexcept;
    std::int64_t now() const;
    std::int64_t retry_at() const noexcept { return m_retry_at.load(); }
    const mod::VerificationRepository& repository() const { return m_repository; }

private:
    struct Budget;
    enum class Preflight { Ready, Defer, Yield, Overridden };
    UpdateDecision command(const data::Update& update, const data::Message& message);
    UpdateDecision arrival(std::int64_t id, const data::Chat& chat, const data::User& subject,
                 std::int64_t date, std::optional<imtg::ChatId> contact, Budget& budget);
    transport::TelegramResult member(imtg::UserId user, Budget& budget);
    transport::TelegramResult call(const data::Request& request, Budget& budget);
    Preflight preflight(const mod::DeliveryTicket& ticket, Budget& budget);
    void dispatch(const std::string& id, Budget& budget);

    transport::TelegramBotApi& m_api;
    imtg::IClock& m_clock;
    const data::User m_bot;
    const Trial m_trial;
    const bool m_metrics;
    mod::VerificationRepository m_repository;
    mod::ChallengeRenderer m_renderer;
    mod::NewcomerVerificationService m_service;
    transport::CancellationSource m_cancel;
    std::atomic<std::int64_t> m_retry_at{0};
    std::atomic<std::int64_t> m_answer_ms{-1};
    Turn m_last_turn; // Coordinator thread only, like the three delivery cursors.
    std::array<std::string, 3> m_after{};
    std::size_t m_first{};
};

} // namespace guardian

#endif
