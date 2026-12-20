#include <imtg/telegram_transport.hpp>

#include <algorithm>
#include <future>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace imtg::telegram_transport {
namespace {

namespace data = telegram::data;

ChatId origin(const data::Update& update)
{
    if (const auto* join = std::get_if<data::ChatJoinRequest>(&update.payload)) {
        return join->chat.id;
    }
    if (const auto* change = std::get_if<data::ChatMemberUpdated>(&update.payload)) {
        return change->chat.id;
    }
    if (const auto* message = std::get_if<data::Message>(&update.payload)) {
        return message->chat.id;
    }
    const auto& query = std::get<data::CallbackQuery>(update.payload);
    return query.message ? query.message->chat.id
                         : ChatId{static_cast<std::int64_t>(query.from.id.value)};
}

struct KeyProgress {
    bool failed{}; // Accessed only by FIFO tasks for this chat.
    bool overloaded{}; // Coordinator only.
};

void dispatch(BotId bot, ReferenceRuntime& runtime, const LongPoller::Handler& handler,
              std::vector<data::Update>& batch, const CancellationToken& stop, PollReport& report)
{
    std::unordered_map<ChatId, std::shared_ptr<KeyProgress>> keys;
    std::vector<std::future<bool>> outcomes;
    std::size_t submitted = 0;
    try {
        outcomes.resize(batch.size());
        for (; submitted < batch.size() && !stop.is_cancelled(); ++submitted) {
            auto& update = batch[submitted];
            if (std::holds_alternative<data::UnsupportedUpdate>(update.payload)) {
                ++report.unsupported;
                break;
            }
            const auto chat = origin(update);
            auto& progress = keys[chat];
            if (!progress) {
                progress = std::make_shared<KeyProgress>();
            }
            if (progress->overloaded) {
                ++report.overloaded;
                continue;
            }
            // A discarded task breaks its promise; it must never count as completed.
            auto task = std::make_shared<std::packaged_task<bool()>>(
                [progress, handler, event = std::move(update)] {
                    if (progress->failed) {
                        return false;
                    }
                    progress->failed = true;
                    const bool committed = handler(event);
                    progress->failed = !committed;
                    return committed;
                });
            auto receipt = task->get_future();
            const auto accepted = runtime.submit_callback({bot, chat, Chat{}},
                [task]() -> Result<void> {
                    (*task)();
                    return {};
                });
            if (accepted) {
                outcomes[submitted] = std::move(receipt);
            } else if (accepted.error().code == ErrorCode::QueueFull) {
                progress->overloaded = true;
                ++report.overloaded;
            } else {
                report.outcome = PollOutcome::Stopped;
                break;
            }
        }
    } catch (...) {
        report.outcome = PollOutcome::Retry;
    }

    bool prefix = true;
    for (std::size_t index = 0; index < submitted; ++index) {
        bool done = false;
        if (outcomes[index].valid()) {
            try {
                done = outcomes[index].get();
                if (done) {
                    ++report.handled;
                }
            } catch (...) {
                done = false;
            }
        }
        prefix = prefix && done;
        if (prefix) {
            report.next_offset = batch[index].update_id + 1;
        }
    }
    if (stop.is_cancelled() || !runtime.failure_status()) {
        report.outcome = PollOutcome::Stopped;
    } else if (report.outcome != PollOutcome::Stopped) {
        if (report.overloaded) {
            report.outcome = PollOutcome::Overloaded;
        } else if (!prefix) {
            report.outcome = PollOutcome::Retry;
        } else if (report.unsupported) {
            report.outcome = PollOutcome::Blocked;
            report.blocked = BlockedUpdate{BlockedReason::Unsupported, batch[submitted].update_id};
        }
    }
}

} // namespace

LongPoller::LongPoller(BotId bot, TelegramBotApi& api, ReferenceRuntime& runtime,
                       Handler handler, data::GetUpdates options)
    : m_bot(bot), m_api(api), m_runtime(runtime), m_handler(std::move(handler)), m_options(options)
{
}

void LongPoller::request_stop() noexcept
{
    m_stop.cancel();
}

void LongPoller::resume() noexcept
{
    m_blocked.reset();
}

bool LongPoller::skip_blocked(std::int64_t update_id) noexcept
{
    if (!m_blocked || m_blocked->update_id != update_id || m_stop.token().is_cancelled()) {
        return false;
    }
    // The decoder validates the identity and reserves headroom for its successor.
    m_options.offset = update_id + 1;
    resume();
    return true;
}

PollReport LongPoller::poll_once()
{
    using std::chrono::ceil;
    using std::chrono::duration_cast;
    using std::chrono::milliseconds;
    using std::chrono::seconds;
    using std::chrono::steady_clock;
    PollReport report;
    report.limit = m_options.limit;
    report.next_offset = m_options.offset;
    const auto stop = m_stop.token();
    if (stop.is_cancelled() || !m_runtime.failure_status()) {
        report.outcome = PollOutcome::Stopped;
        return report;
    }
    if (!m_handler || !m_bot.value) {
        report.outcome = PollOutcome::Rejected;
        return report;
    }
    if (m_blocked) {
        report.outcome = PollOutcome::Blocked;
        report.blocked = m_blocked;
        return report;
    }
    const auto now = steady_clock::now();
    if (now < m_next) {
        report.outcome = PollOutcome::Backoff;
        report.retry_in = ceil<milliseconds>(m_next - now);
        return report;
    }

    auto result = m_api.execute(m_options, stop);
    report.transport = result.outcome;
    if (stop.is_cancelled()) {
        report.outcome = PollOutcome::Stopped;
    } else if (result.succeeded() || result.malformed_update_id) {
        if (!result.updates.empty()) {
            dispatch(m_bot, m_runtime, m_handler, result.updates, stop, report);
        } else if (!result.malformed_update_id) {
            report.next_offset = 0;
        }
        if (report.outcome == PollOutcome::Completed && result.malformed_update_id) {
            report.outcome = PollOutcome::Blocked;
            report.blocked = BlockedUpdate{BlockedReason::Malformed, result.malformed_update_id};
        }
        m_options.offset = report.next_offset;
    } else if (result.transport_failure == HttpFailureKind::ResponseTooLarge
               || (result.transport_failure == HttpFailureKind::MalformedResponse
                   && result.http_status >= 200 && result.http_status < 300)) {
        if (m_options.limit > 1) {
            m_options.limit /= 2;
            report.limit = m_options.limit;
            report.outcome = PollOutcome::Retry;
        } else {
            report.outcome = PollOutcome::Blocked;
            report.blocked = BlockedUpdate{
                result.transport_failure == HttpFailureKind::ResponseTooLarge
                    ? BlockedReason::ResponseTooLarge : BlockedReason::Malformed,
                std::nullopt};
        }
    } else if (result.outcome == TelegramOutcome::InvalidRequest
               || result.outcome == TelegramOutcome::ClientError) {
        report.outcome = PollOutcome::Rejected;
    } else {
        report.outcome = PollOutcome::Retry;
    }

    m_blocked = report.blocked;
    if (report.outcome == PollOutcome::Retry || report.outcome == PollOutcome::Overloaded) {
        const auto delay = milliseconds(250U << m_failures);
        m_failures = (std::min)(m_failures + 1U, 7U);
        report.retry_in = (std::max)(delay, duration_cast<milliseconds>(
            seconds(result.retry_after_seconds.value_or(0))));
        m_next = steady_clock::now() + report.retry_in;
    } else {
        m_failures = 0;
    }
    return report;
}

} // namespace imtg::telegram_transport
