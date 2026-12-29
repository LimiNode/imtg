#include "Application.hpp"
#include "database.hpp"

#include <charconv>
#include <string>

namespace counter {
using namespace imtg;
using example::begin;
using example::checked;
using example::commit;
using example::require;
using example::UpdateDecision;
namespace data = example::data;

namespace {

std::string model_key(const ConversationKey& key)
{
    return "count:1:" + key.encode();
}

std::string encode_model(Model state)
{
    return (state.russian ? "ru:" : "en:") + std::to_string(state.value);
}

template<class T>
T integer(std::string_view text)
{
    T value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size());
    return value;
}

} // namespace

Application::Application(const example::Settings& config, const Tokens& tokens, IClock& clock,
                         IStorageBackend& db, example::net::TelegramBotApi& api)
    : m_config(config), m_tokens(tokens), m_clock(clock), m_db(db), m_api(api),
      m_actions(tokens, clock), m_controls(bind_controls(m_actions)), m_fsm(navigation())
{
}

Snapshot Application::load(UserId owner, ITransaction& tx) const
{
    const ConversationKey key{m_config.bot, ChatId{static_cast<std::int64_t>(owner.value)},
                              UserInChat{owner}};
    Snapshot state{};
    const auto session = checked(SessionRepository{}.load(key, tx));
    const auto record = checked(tx.read("event_journal", model_key(key)));
    const auto target = checked(make_logical_target_identity(key, "counter"));
    const auto applied = checked(m_applied.load(target, tx));
    state.target.target_identity = target;
    if (!session) {
        require(!record && !applied);
        state.session.conversation = key;
        state.session.state = {"counter", 1};
        return state;
    }
    state.session = *session;
    checked(m_fsm.validate_state(session->state));
    require(session->state.name == session->screen.name && session->screen.version == 1);
    require(record && record->revision == session->revision && record->value.size() >= 4);
    state.model = {integer<int>(std::string_view(record->value).substr(3)),
                   record->value.substr(0, 3) == "ru:"};
    require(encode_model(state.model) == record->value
            && state.model.value >= -999999 && state.model.value <= 999999);
    if (applied) {
        state.target = *applied;
        require(applied->confirmed_applied_revision <= session->revision);
        if (applied->confirmed_applied_revision) {
            require(applied->physical_identity.has_value());
            state.message = integer<std::int64_t>(*applied->physical_identity);
            require(state.message > 0);
        }
    }
    return state;
}

Snapshot Application::snapshot(UserId owner) const
{
    auto work = begin(m_db, TransactionMode::ReadOnly);
    return load(owner, *work.transaction());
}

bool Application::settled() const
{
    for (auto owner : m_config.users) {
        auto state = snapshot(owner);
        if (state.session.revision != state.target.confirmed_applied_revision) return false;
    }
    return true;
}

UpdateDecision Application::accept(const data::Update& update)
try
{
    const auto* start = std::get_if<data::Message>(&update.payload);
    const auto* query = std::get_if<data::CallbackQuery>(&update.payload);
    const auto acknowledge = [this, query](bool stale) {
        if (query) {
            // The spinner is not a state change or proof of screen delivery.
            (void)m_api.execute(data::AnswerCallbackQuery{query->id, stale ? "Outdated / Устарело" : ""});
        }
        return UpdateDecision::Committed;
    };
    UserId owner;
    if (start && start->text == "/start" && start->from &&
        m_config.accepts(start->chat, *start->from)) {
        owner = start->from->id;
    } else if (query && query->message && query->message->date > 0
               && query->message->from && query->message->from->is_bot
               && query->message->from->id.value == m_config.bot.value
               && m_config.accepts(query->message->chat, query->from)) {
        owner = query->from.id;
    } else {
        return acknowledge(true);
    }

    // Validate against the confirmed screen, then run only a pure command
    // binding outside storage. Recheck the revision and message in TX1.
    FsmEvent event{{"start", 1}};
    std::optional<Control> control;
    if (query) {
        const auto verified = m_tokens.decode(query->data);
        if (!verified) return acknowledge(true);
        const auto button = checked(decode(verified.value().payload));
        const auto shown = snapshot(owner);
        event.id.name.assign(1, static_cast<char>(button.operation));
        if (!(button.owner == owner) || !shown.message || query->message->message_id != shown.message
            || button.revision != shown.session.revision
            || button.revision != shown.target.confirmed_applied_revision
            || !m_fsm.step(shown.session.state, event)) return acknowledge(true);
        checked(m_actions.invoke(query->data, [&control](const ActionCommand& command) {
            control = checked(decode(command.payload));
            return Result<void>{};
        }));
        require(control && checked(encode(*control)) == verified.value().payload);
    }

    auto work = begin(m_db);
    auto& tx = *work.transaction();
    const UpdateIdentity update_key{m_config.bot, static_cast<std::uint64_t>(update.update_id)};
    if (!checked(ProcessedUpdateRepository{}.record_if_new(update_key, tx))) {
        work.rollback();
        return acknowledge(false);
    }
    auto state = load(owner, tx);
    auto& session = state.session;
    if (session.revision != state.target.confirmed_applied_revision) return UpdateDecision::Blocked;
    if (control) {
        if (state.message != query->message->message_id || control->revision != session.revision) {
            commit(work);
            return acknowledge(true);
        }
        apply(state.model, control->operation);
    }

    // TX1 includes the model, including self-transitions with a new count.
    // The revision also invalidates the previous keyboard after a reset.
    session.state = checked(m_fsm.step(session.state, event)).state;
    session.screen = {session.state.name, session.state.version};
    session.last_transition_at = m_clock.now();
    const auto& key = session.conversation;
    const auto bytes = encode_model(state.model);
    if (!session.revision) {
        session.created_at = session.last_transition_at;
        checked(tx.create_if_absent("event_journal", model_key(key), bytes));
        session = checked(SessionRepository{}.create(session, tx));
    } else {
        checked(tx.write("event_journal", model_key(key), bytes, session.revision));
        session = checked(SessionRepository{}.save(session, session.revision, tx));
    }
    const auto intent = RenderIntentRepository::make_id(key, session.revision);
    checked(RenderIntentRepository{}.append({intent, key, session.revision, {}, {}}, tx));
    commit(work);
    return acknowledge(false);
} catch (...) {
    // LongPoller otherwise treats an escaping handler exception as Retry.
    // Stop intake instead of guessing the outcome of TX1.
    return UpdateDecision::Blocked;
}

} // namespace counter
