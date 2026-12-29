#include "Queue.hpp"
#include "database.hpp"

#include <algorithm>
#include <charconv>

namespace notification {
using example::begin;
using example::checked;
using example::commit;
using example::require;
using State = imtg::OutboxEffectState;

namespace {
constexpr auto ledger = "outbox";
constexpr unsigned max_attempts = 5;

std::uint64_t unix_seconds(imtg::ClockTime time)
{
    require(time >= imtg::ClockTime{});
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count());
}

std::string key(std::string_view id)
{
    constexpr auto alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";
    require(!id.empty() && id.size() <= 48 && id.find_first_not_of(alphabet) == id.npos);
    return "N1:" + std::string(id);
}

std::string encode(const Notice& item)
{
    const auto& event = item.event;
    return key(event.id) + ":" + std::to_string(event.recipient.value) + ":"
        + std::to_string(event.due) + ":" + std::to_string(static_cast<unsigned>(item.state))
        + ":" + std::to_string(item.attempts) + ":" + std::to_string(item.next)
        + ":" + std::to_string(item.message) + ":" + event.text;
}

Notice decode(std::string_view expected, const imtg::StorageRecord& row)
{
    std::string_view bytes = row.value;
    const auto field = [&bytes]() {
        const auto end = bytes.find(':');
        require(end != bytes.npos);
        const auto result = bytes.substr(0, end);
        bytes.remove_prefix(end + 1);
        return result;
    };
    require(field() == "N1");
    Notice item;
    item.event.id = field();
    require(key(item.event.id) == expected);
    item.event.recipient.value = number(field());
    item.event.due = number(field());
    const auto state = number(field());
    require(state <= static_cast<unsigned>(State::Failed));
    item.state = static_cast<State>(state);
    const auto attempts = number(field());
    require(attempts <= max_attempts && ((item.state == State::Pending) == (attempts == 0)));
    item.attempts = static_cast<std::uint32_t>(attempts);
    item.next = number(field());
    const auto message = number(field());
    require(message <= static_cast<std::uint64_t>(INT64_MAX));
    item.message = static_cast<std::int64_t>(message);
    require((item.state == State::Succeeded) == (item.message > 0));
    require(item.next >= item.event.due && (item.state != State::Pending || item.next == item.event.due));
    item.event.text = bytes;
    item.revision = row.revision;
    return item;
}

void save(Notice& item, imtg::UnitOfWork& work)
{
    item.revision = checked(work.transaction()->write(ledger, key(item.event.id),
                                                       encode(item), item.revision));
    commit(work);
}

} // namespace

std::uint64_t number(std::string_view text)
{
    std::uint64_t value{};
    require(!text.empty() && (text.size() == 1 || text.front() != '0'));
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size());
    return value;
}

const char* name(State state)
{
    switch (state) {
    case State::Pending: return "pending";
    case State::ClaimedBeforeDispatch: return "claimed";
    case State::DispatchAdmitted: return "admitted";
    case State::Succeeded: return "sent";
    case State::RetryableFailure: return "deferred";
    case State::UnknownOutcome: return "unknown";
    case State::Failed: return "failed";
    default: throw std::runtime_error("invalid notice state");
    }
}

void Queue::validate(const Event& event) const
{
    require(std::find(m_config.users.begin(), m_config.users.end(), event.recipient) != m_config.users.end());
    require(!event.text.empty() && event.text.size() <= 1024 && event.text.find('\0') == event.text.npos);
    require(event.due <= 4102444800ULL); // one-shot UTC through 2100-01-01
}

bool Queue::enqueue(const Event& event)
{
    validate(event);
    const auto id = key(event.id);
    auto work = begin(m_db);
    auto& tx = *work.transaction();
    if (const auto row = checked(tx.read(ledger, id))) {
        const auto stored = decode(id, *row).event;
        require(stored.recipient == event.recipient && event.due == stored.due && event.text == stored.text);
        return false;
    }
    checked(tx.create_if_absent(ledger, id, encode({event, State::Pending, 0, event.due})));
    commit(work);
    return true;
}

Notice Queue::inspect(std::string_view id) const
{
    auto work = begin(m_db, imtg::TransactionMode::ReadOnly);
    const auto row = checked(work.transaction()->read(ledger, key(id)));
    require(row.has_value());
    auto item = decode(key(id), *row);
    validate(item.event);
    return item;
}

std::optional<Notice> Queue::claim()
{
    auto work = begin(m_db);
    const auto page = checked(work.transaction()->scan_page(ledger, m_cursor, 32));
    const auto time = unix_seconds(m_clock.now());
    for (const auto& entry : page.entries) {
        auto item = decode(entry.key, entry.record);
        validate(item.event);
        const auto eligible = imtg::delivery_eligibility(item.state, item.next <= time, item.next > time);
        if (eligible == imtg::DeliveryEligibility::Wait) continue;
        if (eligible == imtg::DeliveryEligibility::Quarantine) {
            item.state = State::UnknownOutcome;
        } else if (item.attempts >= max_attempts) {
            item.state = State::Failed;
        } else {
            ++item.attempts;
            item.state = State::ClaimedBeforeDispatch;
            item.next = time + 30;
        }
        save(item, work);
        m_cursor = entry.key;
        return item;
    }
    commit(work);
    m_cursor = page.resume_after.value_or(page.entries.size() == 32 ? page.entries.back().key : "");
    return {};
}

void Queue::admit(Notice& claimed)
{
    require(claimed.state == State::ClaimedBeforeDispatch);
    auto work = begin(m_db);
    const auto row = checked(work.transaction()->read(ledger, key(claimed.event.id)));
    require(row && row->revision == claimed.revision && row->value == encode(claimed));
    const auto time = unix_seconds(m_clock.now());
    require(time >= claimed.event.due && time < claimed.next);
    claimed.state = State::DispatchAdmitted;
    claimed.next = time + 30;
    save(claimed, work);
}

std::optional<State> Queue::turn(example::net::TelegramBotApi& api)
{
    using example::net::TelegramOutcome;
    auto item = claim();
    if (!item || item->state != State::ClaimedBeforeDispatch)
        return item ? std::optional<State>(item->state) : std::nullopt;
    admit(*item);
    const auto result = api.send_message({static_cast<std::int64_t>(item->event.recipient.value)},
                                         item->event.text);
    const auto received = m_clock.now();
    const auto time = unix_seconds(received);
    auto work = begin(m_db);
    if (time < item->event.due || time >= item->next) {
        item->state = State::UnknownOutcome;
    } else if (result.succeeded() && result.message_id) {
        item->state = State::Succeeded;
        item->message = result.message_id->value;
    } else if (const auto delay = example::retry_delay(result, item->attempts)) {
        item->state = item->attempts == max_attempts ? State::Failed : State::RetryableFailure;
        // A whole-second deadline must never shorten retry_after or local backoff.
        const auto base = std::chrono::ceil<std::chrono::seconds>(received.time_since_epoch());
        item->next = static_cast<std::uint64_t>(base.count()) + static_cast<std::uint64_t>(delay->count());
    } else if (result.outcome == TelegramOutcome::ClientError
               || result.outcome == TelegramOutcome::InvalidRequest) {
        item->state = State::Failed;
    } else {
        item->state = State::UnknownOutcome;
    }
    save(*item, work);
    return item->state;
}

} // namespace notification
