#ifndef IMTG_GUARDIAN_APPLICATION_HPP
#define IMTG_GUARDIAN_APPLICATION_HPP

#include "Configuration.hpp"

#include <imtg/telegram_transport.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace guardian {

namespace mod = imtg::moderation;
namespace data = imtg::telegram::data;
namespace transport = imtg::telegram_transport;

// One configured scope. Keyed callbacks can overlap; storage revisions own domain ordering.
class Application {
public:
    Application(transport::TelegramBotApi& api, imtg::IClock& clock, imtg::IStorageBackend& backend,
                const data::User& identity, const Configuration& config, mod::IRandomSource& random);

    bool process(const data::Update& update);
    bool maintain(bool allow_delivery = true);
    void stop() noexcept;
    std::int64_t now() const;
    std::int64_t retry_at() const noexcept { return m_retry_at.load(); }
    const mod::VerificationRepository& repository() const { return m_repository; }

private:
    enum class Preflight { Ready, Defer, Overridden };
    bool command(const data::Update& update, const data::Message& message);
    bool arrival(std::int64_t id, const data::Chat& chat, const data::User& subject,
                 std::int64_t date, std::optional<imtg::ChatId> contact);
    transport::TelegramResult member(imtg::UserId user);
    transport::TelegramResult call(const data::Request& request);
    Preflight preflight(const mod::DeliveryTicket& ticket);
    void dispatch(const std::string& id);
    bool notify(const std::string& text);

    transport::TelegramBotApi& m_api;
    imtg::IClock& m_clock;
    const data::User m_bot;
    mod::VerificationRepository m_repository;
    mod::ChallengeRenderer m_renderer;
    mod::NewcomerVerificationService m_service;
    transport::CancellationSource m_cancel;
    std::atomic<std::int64_t> m_retry_at{0};
    std::uint64_t m_after_user{}; // Coordinator thread only.
};

} // namespace guardian

#endif
