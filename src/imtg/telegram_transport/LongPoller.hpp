#ifndef IMTG_TELEGRAM_TRANSPORT_LONG_POLLER_HPP
#define IMTG_TELEGRAM_TRANSPORT_LONG_POLLER_HPP

/// \file imtg/telegram_transport/LongPoller.hpp
/// \brief Standalone, caller-driven polling coordinator in imtg::telegram_transport.

#include "TelegramBotApi.hpp"

#include <imtg/runtime.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

namespace imtg::telegram_transport {

/// \brief Outcome of a bounded read and keyed completion barrier.
enum class PollOutcome {
    Completed, ///< All received updates were handled or explicitly skipped.
    Backoff, ///< No request made; wait for the remaining delay.
    Retry, ///< Transient read or handler failure; retain the unconfirmed suffix.
    Overloaded, ///< Keyed runtime could not admit at least one update.
    Stopped, ///< Cancellation, closed runtime or worker fail-stop.
    Rejected, ///< Invalid configuration or permanent API failure.
    Blocked, ///< Operator decision required; no further reads until resolved.
};

/// \brief Application decision for a single verified update identity.
enum class UpdateDecision {
    Retry, ///< No durable result yet. Retry the unconfirmed suffix with backoff.
    Committed, ///< Work or a deliberate no-op has been committed.
    Blocked, ///< Operator intervention is required before this update can advance.
};

/// \brief Evidence available at an unacknowledged polling barrier.
enum class BlockedReason { Unsupported, Malformed, ResponseTooLarge, Application };

/// \brief A polling barrier without untrusted body data or inferred identifiers.
struct BlockedUpdate {
    BlockedReason reason{}; ///< Why the read cannot advance.
    std::optional<std::int64_t> update_id; ///< Verified ordered identity, absent for unframed data.
};

/// \brief Per-turn evidence; later successful callbacks can replay after a gap.
struct PollReport {
    PollOutcome outcome = PollOutcome::Completed; ///< Coordinator status.
    TelegramOutcome transport = TelegramOutcome::Succeeded; ///< Read result if attempted.
    std::size_t handled{}; ///< Completed application handlers in this batch.
    std::size_t unsupported{}; ///< Unsupported record encountered, never automatically skipped.
    std::size_t overloaded{}; ///< Updates denied by capacity, including their keyed suffix.
    std::int64_t next_offset{}; ///< First unconfirmed update, zero for the oldest available.
    std::chrono::milliseconds retry_in{}; ///< Minimum delay before the next request.
    unsigned limit{}; ///< Maximum batch size on the next read, reduced on framing/size errors.
    std::optional<BlockedUpdate> blocked; ///< Present only at a confirmed polling barrier.
    std::optional<std::chrono::microseconds> dispatch_time; ///< Decoded nonempty batch through local receipts, excluding HTTP read.
};

/// \brief One external owner polls one bot and borrows an existing keyed runtime.
/// \details No worker is created. Calls to poll_once must not overlap or run on a
/// runtime worker. Keep the client, runtime and handler dependencies alive through
/// the last turn and runtime shutdown. This is not a durable inbox.
class LongPoller {
public:
    /// \brief Concurrent across chats. Return true only on committed work or deliberate skip.
    using Handler = std::function<bool(const telegram::data::Update&)>;

    /// \brief Concurrent across chats. Distinguishes transient gaps from permanent barriers.
    using DecisionHandler = std::function<UpdateDecision(const telegram::data::Update&)>;

    /// \brief Creates a polling cursor for a trusted bot identity.
    /// \param bot Identity verified by getMe, never taken from an update.
    /// \param api Borrowed bounded HTTP client.
    /// \param runtime Borrowed scheduler used for all application callbacks.
    /// \param handler Owned callback; must be bounded, replay-safe and never join this poller.
    /// \param options Initial offset, batch size and long-poll timeout.
    LongPoller(BotId bot, TelegramBotApi& api, ReferenceRuntime& runtime, DecisionHandler handler,
               telegram::data::GetUpdates options = {});
    /// \brief Boolean handler variant: true commits and false retries. Cannot declare a barrier.
    /// \param bot Verified bot identity.
    /// \param api Borrowed HTTP client.
    /// \param runtime Borrowed scheduler.
    /// \param handler Bounded replay-safe callback.
    /// \param options Initial polling parameters.
    LongPoller(BotId bot, TelegramBotApi& api, ReferenceRuntime& runtime, Handler handler,
               telegram::data::GetUpdates options = {});
    LongPoller(const LongPoller&) = delete;
    LongPoller& operator=(const LongPoller&) = delete;

    /// \brief Reads at most one batch, draining accepted handlers before advancing the prefix.
    /// \return Explicit overload, unsupported count, next offset and enforced retry delay.
    [[nodiscard]] PollReport poll_once();

    /// \brief Allows the coordinator to reread a blocked record without acknowledging it.
    /// \note Owner thread only, outside a polling turn. Does not undo request_stop().
    void resume() noexcept;

    /// \brief Explicitly discards only the observed barrier on the next successful request submission.
    /// \param update_id Exact identity reviewed by the operator.
    /// \return False for absent, unidentifiable, mismatched or stopped barriers.
    /// \note Owner thread only. Audit the decision before calling; never use for automatic recovery.
    [[nodiscard]] bool skip_blocked(std::int64_t update_id) noexcept;

    /// \brief Thread-safe cooperative stop; in-flight handlers finish, no new turn starts.
    void request_stop() noexcept;

private:
    BotId m_bot;
    TelegramBotApi& m_api;
    ReferenceRuntime& m_runtime;
    DecisionHandler m_handler;
    telegram::data::GetUpdates m_options;
    std::optional<BlockedUpdate> m_blocked;
    CancellationSource m_stop;
    std::chrono::steady_clock::time_point m_next{};
    unsigned m_failures{};
};

} // namespace imtg::telegram_transport

#endif
