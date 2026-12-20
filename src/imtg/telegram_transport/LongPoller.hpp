#ifndef IMTG_TELEGRAM_TRANSPORT_LONG_POLLER_HPP
#define IMTG_TELEGRAM_TRANSPORT_LONG_POLLER_HPP

/// \file imtg/telegram_transport/LongPoller.hpp
/// \brief Standalone, caller-driven polling coordinator in imtg::telegram_transport.

#include "TelegramBotApi.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace imtg::telegram_transport {

/// \brief Outcome of a bounded read and keyed completion barrier.
enum class PollOutcome {
    Completed, ///< All received updates were handled or explicitly skipped.
    Backoff, ///< No request made; wait for the remaining delay.
    Retry, ///< Transient read or handler failure; retain the unconfirmed suffix.
    Overloaded, ///< Keyed runtime could not admit at least one update.
    Stopped, ///< Cancellation, closed runtime or worker fail-stop.
    Rejected, ///< Invalid configuration or permanent API failure.
};

/// \brief Per-turn evidence; later successful callbacks can replay after a gap.
struct PollReport {
    PollOutcome outcome = PollOutcome::Completed; ///< Coordinator status.
    TelegramOutcome transport = TelegramOutcome::Succeeded; ///< Read result if attempted.
    std::size_t handled{}; ///< Completed application handlers in this batch.
    std::size_t unsupported{}; ///< Outside the declared projection, deliberately skipped.
    std::size_t overloaded{}; ///< Updates denied by capacity, including their keyed suffix.
    std::int64_t next_offset{}; ///< First unconfirmed update, zero for the oldest available.
    std::chrono::milliseconds retry_in{}; ///< Minimum delay before the next request.
};

/// \brief One external owner polls one bot and borrows an existing keyed runtime.
/// \details No worker is created. Calls to poll_once must not overlap or run on a
/// runtime worker. Keep the client, runtime and handler dependencies alive through
/// the last turn and runtime shutdown. This is not a durable inbox.
class LongPoller {
public:
    /// \brief Concurrent across chats. Return true only on committed work or deliberate skip.
    using Handler = std::function<bool(const telegram::data::Update&)>;

    /// \brief Creates a polling cursor for a trusted bot identity.
    /// \param bot Identity verified by getMe, never taken from an update.
    /// \param api Borrowed bounded HTTP client.
    /// \param runtime Borrowed scheduler used for all application callbacks.
    /// \param handler Owned callback; must be bounded, replay-safe and never join this poller.
    /// \param options Initial offset, batch size and long-poll timeout.
    LongPoller(BotId bot, TelegramBotApi& api, ReferenceRuntime& runtime, Handler handler,
               telegram::data::GetUpdates options = {});
    LongPoller(const LongPoller&) = delete;
    LongPoller& operator=(const LongPoller&) = delete;

    /// \brief Reads at most one batch, draining accepted handlers before advancing the prefix.
    /// \return Explicit overload, unsupported count, next offset and enforced retry delay.
    [[nodiscard]] PollReport poll_once();

    /// \brief Thread-safe cooperative stop; in-flight handlers finish, no new turn starts.
    void request_stop() noexcept;

private:
    BotId m_bot;
    TelegramBotApi& m_api;
    ReferenceRuntime& m_runtime;
    Handler m_handler;
    telegram::data::GetUpdates m_options;
    CancellationSource m_stop;
    std::chrono::steady_clock::time_point m_next{};
    unsigned m_failures{};
};

} // namespace imtg::telegram_transport

#endif
