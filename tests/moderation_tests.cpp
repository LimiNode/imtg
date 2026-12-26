#include <imtg/moderation.hpp>
#ifdef IMTG_TEST_MDBX
#include <imtg/storage/mdbx_storage.hpp>
#endif

#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <string>
#include <utility>
#include <variant>

namespace {

namespace mod = imtg::moderation;
namespace data = imtg::telegram::data;
using mod::ChallengeStatus;
using mod::DeliveryOutcome;
using mod::Disposition;
using imtg::OutboxEffectState;
using imtg::UserId;

constexpr mod::Scope scope{{91}, {-77}};
constexpr std::int64_t start = 1700000000;
constexpr imtg::ChatId contact{12345};
constexpr UserId user{8};
constexpr mod::SigningKey key{1, 2, 3, 4};

class DeterministicRandomSource final : public mod::IRandomSource {
public:
    bool fill(std::uint8_t* bytes, std::size_t count) noexcept override
    {
        if (fail) {
            return false;
        }
        std::fill_n(bytes, count, 0);
        const auto seed = draws.fetch_add(1);
        bytes[0] = static_cast<std::uint8_t>(seed);
        bytes[1] = static_cast<std::uint8_t>(seed >> 8);
        // Keep the shuffle seed constant, forcing the identical-layout fallback on some inputs.
        return true;
    }

    std::atomic<unsigned> draws{1};
    bool fail{};
};

mod::ModerationPolicyRecord policy()
{
    mod::ModerationPolicyRecord result;
    result.scope = scope;
    result.enabled = true;
    result.dry_run = false;
    return result;
}

mod::Administrator admin(std::int64_t update)
{
    data::ChatMember actor;
    actor.user = {{77}, false, "owner"};
    actor.status = data::MemberStatus::Administrator;
    actor.can_invite_users = actor.can_restrict_members = true;
    return {update, scope, actor};
}

mod::Arrival join(std::int64_t id = 1, UserId subject = user, bool post = false)
{
    mod::Arrival result;
    result.source = post ? mod::SourceKind::PostJoin : mod::SourceKind::JoinRequest;
    result.chat = {scope.chat, data::ChatType::Supergroup};
    result.contact = post ? scope.chat : contact;
    result.update_id = id;
    result.date = start;
    result.user = {subject, false, "any", "shared"};
    result.bot = admin(0).member;
    result.bot.user = {{91}, true, "Bot"};
    result.subject.user = result.user;
    result.subject.status = post ? data::MemberStatus::Member : data::MemberStatus::Left;
    result.subject.is_member = post;
    return result;
}

template<typename T>
T get(imtg::Result<T> result)
{
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
    return std::move(result).value();
}

struct Fixture {
    explicit Fixture(imtg::IStorageBackend& backend, bool bootstrap = true,
                     mod::ModerationPolicyRecord settings = policy())
        : repo(backend, scope), service(repo, random, renderer)
    {
        if (bootstrap) {
            CHECK(service.configure(settings, {}, start));
        }
    }

    mod::AdmittedEffect admit(const std::string& id, std::int64_t now = start)
    {
        auto ticket = get(service.claim(id, now));
        CHECK(ticket);
        return get(service.admit(*ticket, now));
    }

    void confirm(const mod::AdmittedEffect& effect, std::int64_t now = start)
    {
        const auto record = std::holds_alternative<data::SendMessage>(effect.request)
            || std::holds_alternative<data::EditMessageText>(effect.request);
        imtg::ChatId chat{};
        if (record) {
            chat = get(repo.challenge(effect.ticket.id))->message_chat_id;
        }
        CHECK(get(service.complete(effect.ticket, {DeliveryOutcome::Confirmed, chat, 51}, now))
              == OutboxEffectState::Succeeded);
    }

    void observe_removal(std::int64_t now)
    {
        const auto record = active();
        CHECK(record.status == ChallengeStatus::UnbanPlanned);
        CHECK(!get(service.claim(record.id, now)));
        data::ChatMember removed;
        removed.user.id = record.user;
        removed.status = data::MemberStatus::Kicked;
        removed.until_date = record.removal_until;
        CHECK(get(service.depart(++update, scope.chat, removed, {scope.bot.value}, now, now)).disposition
              == Disposition::Planned);
    }

    mod::NewcomerChallengeRecord active()
    {
        auto current = get(repo.active(user));
        CHECK(current);
        return *current;
    }

    std::string begin(mod::Arrival arrival = join())
    {
        auto decision = get(service.arrive(arrival, start));
        CHECK(decision.disposition == Disposition::Planned);
        const auto& id = decision.challenge_id;
        if (arrival.source == mod::SourceKind::PostJoin) {
            auto restriction = admit(id);
            const auto& request = std::get<data::RestrictChatMember>(restriction.request);
            CHECK(request.until_date >= start + 120 && !request.permissions.can_send_messages);
            confirm(restriction);
        }
        auto send = admit(id);
        const auto& prompt = std::get<data::SendMessage>(send.request);
        CHECK(!prompt.reply_markup && prompt.chat_id == arrival.contact);
        confirm(send);
        auto edit = admit(id);
        CHECK(std::get<data::EditMessageText>(edit.request).reply_markup);
        confirm(edit);
        CHECK(active().status == ChallengeStatus::AwaitingInput);
        return id;
    }

    data::CallbackQuery query(bool correct = true)
    {
        const auto record = active();
        const auto& puzzle = record.puzzle;
        const auto& target = puzzle.expected_sequence.at(puzzle.progress);
        const auto markup = get(renderer.keyboard(record));
        data::CallbackQuery result;
        result.id = "cb-" + std::to_string(++update);
        result.from = join().user;
        result.message = data::Message{{record.message_chat_id, data::ChatType::Private}, 51, start};
        for (const auto& row : markup.inline_keyboard) {
            for (const auto& button : row) {
                CHECK(button.callback_data.size() == 64);
                if ((button.text == target) == correct) {
                    result.data = button.callback_data;
                    return result;
                }
            }
        }
        throw std::runtime_error("missing button");
    }

    mod::Decision click(const data::CallbackQuery& query, std::int64_t now = start)
    {
        const auto result = get(service.callback(++update, query, now));
        auto answer = admit(result.answer_id, now);
        const auto& request = std::get<data::AnswerCallbackQuery>(answer.request);
        CHECK(request.callback_query_id == query.id);
        CHECK(request.text.empty() == (result.disposition != Disposition::Foreign
            && result.disposition != Disposition::Passed && result.disposition != Disposition::Failed));
        confirm(answer, now);
        return result;
    }

    void advance()
    {
        const auto before = active();
        CHECK(click(query()).disposition == Disposition::Progress);
        const auto after = active();
        CHECK(before.puzzle.permutation != after.puzzle.permutation);
        CHECK(before.puzzle.progress + 1 == after.puzzle.progress);
        CHECK(before.puzzle.generation + 1 == after.puzzle.generation);
        confirm(admit(before.id));
    }

    void solve()
    {
        const auto size = active().puzzle.expected_sequence.size();
        while (active().puzzle.progress + 1 < size) {
            advance();
        }
        CHECK(click(query()).disposition == Disposition::Passed);
    }

    mod::VerificationRepository repo;
    DeterministicRandomSource random;
    mod::ChallengeRenderer renderer{key};
    mod::NewcomerVerificationService service;
    std::int64_t update = 100;
};

void callbacks_and_trust()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin();
    CHECK(get(f.service.arrive(join(), start)).disposition == Disposition::Duplicate);
    CHECK(f.active().id == id);
    const auto before = f.active();
    const auto valid = f.query();
    CHECK(f.query().data == valid.data);
    const auto draws = f.random.draws.load();
    CHECK(get(f.renderer.keyboard(before)).inline_keyboard.size() == 2);
    CHECK(f.random.draws == draws);
    auto wrong = valid;
    wrong.from.id = {9};
    CHECK(f.click(wrong).disposition == Disposition::Foreign);
    wrong = valid;
    wrong.message->message_id = 52;
    CHECK(f.click(wrong).disposition == Disposition::Invalid);
    wrong = valid;
    wrong.message->chat.id = {-99};
    CHECK(f.click(wrong).disposition == Disposition::Invalid);
    wrong = valid;
    wrong.data.back() = wrong.data.back() == '0' ? '1' : '0';
    CHECK(f.click(wrong).disposition == Disposition::Invalid);
    wrong.data = "G1";
    CHECK(f.click(wrong).disposition == Disposition::Invalid);
    CHECK(f.active().revision == before.revision);
    auto forged = before;
    ++forged.policy.scope.bot.value;
    CHECK(!f.renderer.choice(forged, valid.data));
    forged = before;
    ++forged.expires_at;
    CHECK(!f.renderer.choice(forged, valid.data));
    forged = before;
    --forged.policy.scope.chat.value;
    CHECK(!f.renderer.choice(forged, valid.data));
    f.advance();
    const auto changed = f.active().revision;
    CHECK(f.click(valid).disposition == Disposition::Invalid);
    CHECK(f.active().revision == changed);
    f.solve();
    CHECK(!get(f.repo.trust(user)));
    const auto approval = f.admit(id);
    CHECK(std::holds_alternative<data::ApproveChatJoinRequest>(approval.request));
    f.confirm(approval);
    CHECK(!get(f.repo.active(user)));
    CHECK(get(f.repo.challenge(id))->status == ChallengeStatus::Approved);
    CHECK(get(f.repo.trust(user))->trusted);
    const auto cleanup = f.admit("#" + id);
    CHECK(std::get<data::DeleteMessage>(cleanup.request).message_id == 51);
    f.confirm(cleanup);
    const auto trusted = get(f.service.arrive(join(3), start + 1));
    CHECK(trusted.disposition == Disposition::Trusted);
    CHECK(std::holds_alternative<data::ApproveChatJoinRequest>(f.admit(trusted.challenge_id, start + 1).request));
    CHECK(!f.service.set_trust(user, false, admin(8), start + 1));
    auto page = get(f.repo.journal(0, 3));
    CHECK(page.size() == 3 && page[0].event == mod::JournalEvent::PolicyChanged);
    CHECK(get(f.repo.journal(3, 1)).at(0).sequence == 4);
}

void permissions_and_word()
{
    imtg::InMemoryStorageBackend backend;
    auto p = policy();
    p.enabled_challenge_types = mod::Presets::Word;
    p.locale = mod::Locale::Russian;
    Fixture f(backend, true, p);
    auto post = join(1, user, true);
    post.subject.status = data::MemberStatus::Restricted;
    post.subject.permissions.can_react_to_messages = true;
    post.subject.permissions.can_send_photos = true;
    post.subject.until_date = start + 3600;
    const auto id = f.begin(post);
    const auto before = f.active();
    CHECK(before.puzzle.type == mod::ChallengeType::Word);
    CHECK(before.puzzle.permutation.size() == 9);
    CHECK(before.puzzle.expected_sequence.at(0) == "К");
    CHECK(before.restriction_until == start + 3600 && before.restricted);
    f.solve();
    const auto restore = f.admit(id);
    const auto& request = std::get<data::RestrictChatMember>(restore.request);
    CHECK(request.permissions.can_react_to_messages && request.permissions.can_send_photos);
    CHECK(!request.permissions.can_send_messages && !request.permissions.can_send_videos);
    CHECK(request.until_date == post.subject.until_date);
    f.confirm(restore);
    CHECK(get(f.repo.challenge(id))->status == ChallengeStatus::Trusted);

    imtg::InMemoryStorageBackend second;
    Fixture same(second, true, p);
    CHECK(same.begin(post) == id);
    CHECK(same.active().puzzle.permutation == before.puzzle.permutation);
}


void rights_bounds_and_admin()
{
    imtg::InMemoryStorageBackend backend;
    auto p = policy();
    p.max_active_challenges = 2;
    p.max_challenges_per_user_window = 2;
    Fixture f(backend, true, p);
    auto update = join();
    update.bot.can_invite_users = false;
    CHECK(get(f.service.arrive(update, start)).disposition == Disposition::MissingRights);
    update = join(2, user, true);
    update.bot.can_restrict_members = false;
    CHECK(get(f.service.arrive(update, start)).disposition == Disposition::MissingRights);
    update = join(3);
    update.subject.is_member = true;
    CHECK(get(f.service.arrive(update, start)).disposition == Disposition::Ignored);
    update = join(4);
    update.user.is_bot = update.subject.user.is_bot = true;
    CHECK(get(f.service.arrive(update, start)).disposition == Disposition::Ignored);
    update = join(5);
    update.subject.status = data::MemberStatus::Administrator;
    CHECK(get(f.service.arrive(update, start)).disposition == Disposition::Ignored);
    CHECK(get(f.service.arrive(join(6), start + 300)).disposition == Disposition::Expired);
    auto late = get(f.service.arrive(join(7), start + 295));
    CHECK(late.disposition == Disposition::Expired && late.challenge_id.empty());
    CHECK(get(f.service.maintain(start + 300, 1)).ready.empty());
    CHECK(!get(f.repo.active(user)));

    auto settings = *get(f.repo.policy());
    settings.dry_run = true;
    auto invalid_admin = admin(15);
    invalid_admin.member.can_restrict_members = false;
    CHECK(!f.service.configure(settings, invalid_admin, start));
    CHECK(f.service.configure(settings, admin(15), start));
    CHECK(!f.service.configure(settings, admin(16), start));
    CHECK(get(f.service.arrive(join(8), start)).disposition == Disposition::DryRun);
    settings = *get(f.repo.policy());
    settings.dry_run = false;
    settings.bot_account_policy = mod::BotAccountPolicy::Reject;
    CHECK(f.service.configure(settings, admin(17), start));
    update = join(9);
    update.user.is_bot = update.subject.user.is_bot = true;
    auto bot_decision = get(f.service.arrive(update, start));
    CHECK(f.active().status == ChallengeStatus::DeclinePlanned);
    f.confirm(f.admit(bot_decision.challenge_id));

    const auto id = get(f.service.arrive(join(10), start)).challenge_id;
    auto stale = get(f.service.claim(id, start));
    CHECK(stale);
    CHECK(get(f.service.set_trust(user, true, admin(18), start)).disposition == Disposition::Overridden);
    CHECK(!f.service.admit(*stale, start));
    CHECK(f.active().status == ChallengeStatus::ApprovalPlanned);
    CHECK(f.service.set_trust(user, false, admin(19), start));
    CHECK(!get(f.repo.active(user)));
    CHECK(!get(f.repo.trust(user))->trusted);
    CHECK(get(f.service.arrive(join(11), start)).disposition == Disposition::RateLimited);

    for (unsigned i = 0; i < 2; ++i) {
        CHECK(get(f.service.arrive(join(20 + i, UserId{100 + i}), start)).disposition == Disposition::Planned);
    }
    const auto before = backend.record_count();
    for (unsigned i = 0; i < 1000; ++i) {
        CHECK(get(f.service.arrive(join(1000 + i, UserId{1000 + i}), start)).disposition
              == Disposition::AtCapacity);
    }
    CHECK(backend.record_count() == before);
    CHECK(!f.service.maintain(start, 0) && !f.service.maintain(start, 257));
    auto page = get(f.service.maintain(start + 30, 1));
    CHECK(page.expired == 1 && page.examined == 1 && page.next_user);
    page = get(f.service.maintain(start + 30, 1, page.next_user));
    CHECK(page.expired == 1 && !page.next_user);
}


void unknown_and_retries()
{
    for (const bool approve : {false, true}) {
        imtg::InMemoryStorageBackend backend;
        Fixture f(backend);
        auto id = f.begin();
        if (approve) {
            f.solve();
        } else {
            CHECK(f.service.expire(id, f.active().revision, start + 30));
        }
        auto decision = f.admit(id, start + 31);
        CHECK(std::holds_alternative<data::ApproveChatJoinRequest>(decision.request) == approve);
        CHECK(get(f.service.complete(decision.ticket, {}, start + 32)) == OutboxEffectState::UnknownOutcome);
        CHECK(!get(f.service.claim(id, start + 100)));
        CHECK(f.active().status == ChallengeStatus::UnknownOutcome);
        CHECK(!get(f.repo.trust(user)));
        CHECK(!f.service.complete(decision.ticket, {DeliveryOutcome::Confirmed}, start + 33));
    }

    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin(join(1, user, true));
    CHECK(f.click(f.query()).disposition == Disposition::Progress);
    auto edit = f.admit(id);
    CHECK(get(f.service.complete(edit.ticket, {}, start)) == OutboxEffectState::UnknownOutcome);
    CHECK(get(f.service.maintain(start + 300, 10)).ready.empty());
    CHECK(f.active().status == ChallengeStatus::UnknownOutcome);
    CHECK(!get(f.service.claim(id, start + 300)));

    imtg::InMemoryStorageBackend second;
    Fixture g(second);
    auto next = get(g.service.arrive(join(), start)).challenge_id;
    auto first = g.admit(next);
    CHECK(get(g.service.complete(first.ticket, {DeliveryOutcome::Retryable, {}, 0, 7}, start))
          == OutboxEffectState::RetryableFailure);
    CHECK(!get(g.service.claim(next, start + 6)));
    auto retry = g.admit(next, start + 7);
    CHECK(retry.ticket.token.value > first.ticket.token.value);
    CHECK(!g.service.complete(first.ticket, {DeliveryOutcome::Confirmed, contact, 51}, start + 7));
    CHECK(get(g.service.maintain(start + 38, 4)).uncertain == 1);
    CHECK(!g.service.complete(retry.ticket, {DeliveryOutcome::Confirmed, contact, 51}, start + 38));
    CHECK(g.active().status == ChallengeStatus::UnknownOutcome);
}

void scheduler_yield()
{
    imtg::InMemoryStorageBackend backend;
    auto settings = policy();
    settings.delivery_timeout = 240;
    Fixture f(backend, true, settings);
    auto now = start;
    const auto id = get(f.service.arrive(join(), now)).challenge_id;
    auto claim = *get(f.service.claim(id, now));
    for (unsigned i = 0; i < 6; ++i) {
        const auto old = claim;
        now += 30;
        CHECK(!f.service.yield_claim(old, now));
        CHECK(f.service.maintain(now, 2));
        claim = *get(f.service.claim(id, now));
        CHECK(claim.token.value > old.token.value && !f.service.admit(old, now));
    }
    for (unsigned i = 0; i < 7; ++i) {
        CHECK(get(f.service.yield_claim(claim, now)) == OutboxEffectState::Pending);
        CHECK(!f.service.admit(claim, now) && !get(f.service.claim(id, now)));
        claim = *get(f.service.claim(id, ++now));
    }
    const auto admission = get(f.service.admit(claim, now));
    CHECK(!f.service.yield_claim(admission.ticket, now));
    CHECK(get(f.service.complete(admission.ticket, {DeliveryOutcome::NotStarted}, now))
          == OutboxEffectState::Pending);
    for (unsigned i = 0; i < 5; ++i) {
        claim = *get(f.service.claim(id, ++now));
        CHECK(get(f.service.defer(claim, now)) == (i == 4
            ? OutboxEffectState::Failed : OutboxEffectState::RetryableFailure));
        now += 1 << i;
    }
}

void preflight_retry()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    auto id = get(f.service.arrive(join(), start)).challenge_id;
    const auto claim = *get(f.service.claim(id, start));
    CHECK(get(f.service.defer(claim, start, 7)) == OutboxEffectState::RetryableFailure);
    CHECK(!f.service.admit(claim, start) && !f.service.defer(claim, start));
    CHECK(!get(f.service.claim(id, start + 6)));
    const auto send = f.admit(id, start + 7);
    CHECK(send.ticket.token.value > claim.token.value);
    CHECK(!f.service.defer(send.ticket, start + 7));
    f.confirm(send, start + 7);
    std::int64_t now = start + 7;
    for (unsigned attempt = 0; attempt < 5; ++attempt) {
        const auto edit = *get(f.service.claim(id, now));
        CHECK(get(f.service.defer(edit, now)) == (attempt == 4
            ? OutboxEffectState::Failed : OutboxEffectState::RetryableFailure));
        now += 1 << attempt;
    }
    CHECK(!get(f.repo.active(user)));
    CHECK(get(f.repo.challenge(id))->status == ChallengeStatus::Undelivered);
    CHECK(!get(f.service.claim(id, now)));
}

void sanction_and_fences()
{
    imtg::InMemoryStorageBackend backend;
    auto p = policy();
    p.max_attempts = 1;
    Fixture f(backend, true, p);
    auto id = f.begin(join(1, user, true));
    CHECK(f.click(f.query(false)).disposition == Disposition::Failed);
    CHECK(f.active().status == ChallengeStatus::SanctionPlanned);
    auto ban = f.admit(id);
    CHECK(std::holds_alternative<data::BanChatMember>(ban.request));
    CHECK(std::get<data::BanChatMember>(ban.request).until_date == start + 300);
    f.confirm(ban);
    f.observe_removal(start);
    CHECK(!f.service.complete(ban.ticket, {DeliveryOutcome::Confirmed}, start));
    const auto pending = get(f.service.claim(id, start));
    CHECK(pending && f.service.set_trust(user, false, admin(130), start));
    CHECK(!f.service.admit(*pending, start));
    auto unban = f.admit(id);
    CHECK(std::holds_alternative<data::UnbanChatMember>(unban.request));
    f.confirm(unban);
    CHECK(get(f.repo.challenge(id))->status == ChallengeStatus::Removed);

    imtg::InMemoryStorageBackend second;
    Fixture g(second);
    auto entry = g.begin(join(1, user, true));
    auto previous = g.active();
    auto result = get(g.service.expire(entry, previous.revision, start + 30));
    CHECK(result.disposition == Disposition::Expired);
    auto stale = get(g.service.claim(entry, start + 30));
    CHECK(stale && g.service.set_trust(user, true, admin(20), start + 30));
    CHECK(!g.service.admit(*stale, start + 31));
    CHECK(!g.service.expire(entry, previous.revision, start + 31));
    auto restore = g.admit(entry, start + 31);
    CHECK(std::get<data::RestrictChatMember>(restore.request).permissions.can_send_messages);
    g.confirm(restore, start + 31);
}

void last_click_versus_expiry()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin();
    for (unsigned step = 0; step < 3; ++step) {
        f.advance();
    }
    const auto record = f.active();
    const auto last = f.query();
    const auto now = record.expires_at;
    std::promise<void> go;
    auto ready = go.get_future().share();
    auto expiry = std::async(std::launch::async, [&f, ready, &record, now] {
        ready.wait();
        return f.service.expire(record.id, record.revision, now);
    });
    auto click = std::async(std::launch::async, [&f, ready, &last, now] {
        ready.wait();
        return f.service.callback(510, last, now - 1);
    });
    go.set_value();
    const auto expired = expiry.get();
    const auto passed = click.get();
    const bool won_expiry = expired && expired.value().disposition == Disposition::Expired;
    const bool won_click = passed && passed.value().disposition == Disposition::Passed;
    CHECK(won_expiry != won_click);
    CHECK(f.active().status == (won_click ? ChallengeStatus::ApprovalPlanned : ChallengeStatus::DeclinePlanned));
    CHECK(!f.service.expire(id, record.revision, now + 1));
    const auto winner = f.admit(id, now);
    CHECK(std::holds_alternative<data::ApproveChatJoinRequest>(winner.request) == won_click);
}

void storage_faults()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    f.random.fail = true;
    CHECK(!f.service.arrive(join(), start));
    f.random.fail = false;
    backend.set_failure_injection({false, true});
    CHECK(!f.service.arrive(join(), start));
    CHECK(!get(f.repo.active(user)));
    const auto id = get(f.service.arrive(join(), start)).challenge_id;
    auto ticket = get(f.service.claim(id, start));
    CHECK(ticket);
    backend.set_failure_injection({false, false, false, true});
    auto uncertain = f.service.admit(*ticket, start);
    CHECK(!uncertain && uncertain.error().code == imtg::ErrorCode::StorageUnknownCommit);
    CHECK(!f.service.admit(*ticket, start));
    CHECK(get(f.service.maintain(start + 31, 8)).uncertain == 1);
    CHECK(f.active().status == ChallengeStatus::UnknownOutcome);
}

#ifdef IMTG_TEST_MDBX
void reopen()
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    imtg::MdbxStorageConfig config;
    config.path = (std::filesystem::current_path() / ("guardian-" + std::to_string(stamp))).string();
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    mod::NewcomerChallengeRecord snapshot;
    data::CallbackQuery next;
    {
        auto backend = get(imtg::MdbxStorageBackend::open(config));
        Fixture f(*backend);
        f.begin();
        f.advance();
        snapshot = f.active();
        next = f.query();
        CHECK(backend->close());
    }
    {
        auto backend = get(imtg::MdbxStorageBackend::open(config));
        Fixture f(*backend, false);
        const auto loaded = f.active();
        CHECK(loaded.id == snapshot.id && loaded.expires_at == snapshot.expires_at);
        CHECK(loaded.puzzle.progress == 1 && loaded.puzzle.permutation == snapshot.puzzle.permutation);
        CHECK(f.query().data == next.data);
        f.update = 500;
        CHECK(f.click(next).disposition == Disposition::Progress);
        auto edit = f.admit(snapshot.id);
        CHECK(std::holds_alternative<data::EditMessageText>(edit.request));
        CHECK(backend->close());
    }
    {
        auto backend = get(imtg::MdbxStorageBackend::open(config));
        Fixture f(*backend, false);
        CHECK(get(f.service.maintain(start + 40, 4)).uncertain == 1);
        CHECK(f.active().status == ChallengeStatus::UnknownOutcome);
        CHECK(!get(f.service.claim(snapshot.id, start + 40)));
        CHECK(backend->close());
    }
}
#endif


void changed_policy_and_close_deadline()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin(join(1, user, true));
    const auto decision = f.click(f.query());
    CHECK(decision.disposition == Disposition::Progress);
    auto stale = get(f.service.claim(id, start));
    auto updated = *get(f.repo.policy());
    updated.dry_run = true;
    CHECK(f.service.configure(updated, admin(71), start));
    CHECK(!f.service.admit(*stale, start));
    CHECK(get(f.service.maintain(start, 1)).expired == 1);
    auto restore = f.admit(id);
    CHECK(std::get<data::RestrictChatMember>(restore.request).permissions.can_send_messages);
    f.confirm(restore);
    CHECK(!get(f.repo.trust(user)));
    CHECK(get(f.repo.challenge(id))->status == ChallengeStatus::Restored);

    imtg::InMemoryStorageBackend second;
    Fixture g(second);
    auto post = join(1, user, true);
    post.subject.status = data::MemberStatus::Restricted;
    post.subject.until_date = start + 40;
    const auto another = g.begin(post);
    g.solve();
    CHECK(!get(g.service.claim(another, start)));
    const auto later = g.admit(another, start + 41);
    const auto& lift = std::get<data::RestrictChatMember>(later.request);
    CHECK(lift.until_date == 0 && lift.permissions.can_send_messages);
    auto policy_change = *get(g.repo.policy());
    policy_change.enabled = false;
    CHECK(g.service.configure(policy_change, admin(72), start + 41));
    g.confirm(later, start + 41);
    CHECK(!get(g.repo.trust(user)));
    CHECK(get(g.repo.challenge(another))->status == ChallengeStatus::Restored);
}


void duplicate_after_override()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto member = join(10, user, true);
    const auto service_message = join(11, user, true);
    const auto id = get(f.service.arrive(member, start)).challenge_id;
    const auto duplicate = get(f.service.arrive(service_message, start));
    CHECK(duplicate.disposition == Disposition::Duplicate && duplicate.challenge_id == id);
    const auto count = backend.record_count();
    CHECK(get(f.service.arrive(service_message, start)).disposition == Disposition::Duplicate);
    CHECK(backend.record_count() == count);
    const auto other = get(f.service.arrive(join(11, UserId{9}, true), start));
    CHECK(other.disposition == Disposition::Planned && other.challenge_id != id);
    CHECK(f.service.set_trust(user, false, admin(12), start + 1));
    CHECK(!get(f.repo.active(user)));

    // A previous gap on an unrelated key can replay the later source update.
    CHECK(get(f.service.arrive(service_message, start + 2)).disposition == Disposition::Duplicate);
    CHECK(!get(f.repo.active(user)) && !get(f.service.claim(id, start + 2)));
    CHECK(get(f.service.arrive(join(13, user, true), start + 3)).disposition == Disposition::Planned);
}

void external_override()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = get(f.service.arrive(join(), start)).challenge_id;
    const auto claim = *get(f.service.claim(id, start));
    auto forged = claim;
    ++forged.scope.bot.value;
    CHECK(!f.service.admit(forged, start));
    forged = claim;
    forged.operation = mod::Operation::Ban;
    CHECK(!f.service.supersede(forged, start));
    CHECK(get(f.service.supersede(claim, start)).disposition == Disposition::Overridden);
    CHECK(!f.service.admit(claim, start));
    CHECK(!get(f.repo.active(user)) && !get(f.repo.trust(user)));
    CHECK(get(f.repo.challenge(id))->status == ChallengeStatus::Overridden);
}

void replay_decisions()
{
    for (const auto outcome : {Disposition::Ignored, Disposition::Expired,
                               Disposition::AtCapacity, Disposition::RateLimited}) {
        imtg::InMemoryStorageBackend backend;
        auto settings = policy();
        settings.enabled = outcome != Disposition::Ignored;
        settings.max_active_challenges = 1;
        settings.max_challenges_per_user_window = 1;
        Fixture f(backend, true, settings);
        if (outcome == Disposition::AtCapacity || outcome == Disposition::RateLimited) {
            CHECK(f.service.arrive(join(1), start));
            if (outcome == Disposition::RateLimited) CHECK(f.service.set_trust(user, false, admin(2), start));
        }
        auto event = join(3, UserId{outcome == Disposition::AtCapacity ? 99U : 8U}, true);
        const auto now = start + (outcome == Disposition::Expired ? 60 : 0);
        CHECK(get(f.service.arrive(event, now)).disposition == outcome);
        settings = *get(f.repo.policy());
        settings.enabled = true;
        settings.timeout = 120;
        settings.max_active_challenges = 4;
        settings.max_challenges_per_user_window = 4;
        CHECK(f.service.configure(settings, admin(4), now));
        CHECK(get(f.service.arrive(event, now)).disposition == Disposition::Duplicate);
        CHECK(!get(f.repo.active(event.user.id)));
    }
}

void rejected_compensation()
{
    for (const bool remove : {true, false}) {
        imtg::InMemoryStorageBackend backend;
        Fixture f(backend);
        const auto id = f.begin(join(1, user, true));
        if (remove) {
            CHECK(f.service.expire(id, f.active().revision, start + 30));
            f.confirm(f.admit(id, start + 30), start + 30);
            f.observe_removal(start + 30);
        } else {
            f.solve();
        }
        const auto cleanup = f.admit(id, start + 31);
        CHECK(cleanup.ticket.operation == (remove ? mod::Operation::Unban : mod::Operation::Restore));
        CHECK(f.service.complete(cleanup.ticket, {DeliveryOutcome::Rejected}, start + 31));
        CHECK(get(f.repo.active(user)).has_value());
        CHECK(!get(f.service.claim(id, start + 100)));
    }
}

void different_request()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin();
    const auto old_choice = f.query();
    auto next = join(2);
    next.date += 4;
    next.contact = {345};
    const auto replacement = get(f.service.arrive(next, start + 4));
    CHECK(replacement.disposition == Disposition::Planned && replacement.challenge_id != id);
    CHECK(f.click(old_choice, start + 4).disposition == Disposition::Stale);
    CHECK(!get(f.service.claim(id, start + 5)));
}

void delayed_display()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = get(f.service.arrive(join(), start)).challenge_id;
    f.confirm(f.admit(id, start + 3), start + 12);
    const auto edit = f.admit(id, start + 16);
    const auto markup = std::get<data::EditMessageText>(edit.request).reply_markup;
    f.confirm(edit, start + 22);
    CHECK(f.active().expires_at == start + 52);
    CHECK(f.renderer.choice(f.active(), markup->inline_keyboard.front().front().callback_data));
    CHECK(!get(f.service.maintain(start + 35, 1)).expired);
}

void auxiliary_fairness()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    data::CallbackQuery query;
    query.from.id = user;
    for (int i = 10; i <= 14; ++i) {
        query.id = std::to_string(i);
        const auto id = get(f.service.callback(i, query, start)).answer_id;
        if (i < 14) {
            const auto admitted = f.admit(id);
            CHECK(f.service.complete(admitted.ticket, {DeliveryOutcome::Retryable, {}, 0, 7}, start));
        }
    }
    for (int page = 0; page < 4; ++page) {
        const auto ready = get(f.service.maintain(start + 1, 2)).ready;
        if (std::find(ready.begin(), ready.end(), "!14") != ready.end()) return;
    }
    CHECK(false && "delayed first page starved a ready answer");
}

void full_retry_budget_and_override()
{
    for (const bool remove : {true, false}) {
        imtg::InMemoryStorageBackend backend;
        Fixture f(backend);
        const auto id = f.begin(join(1, user, true));
        std::int64_t now = start;
        if (remove) {
            now += 30;
            CHECK(f.service.expire(id, f.active().revision, now));
            f.confirm(f.admit(id, now), now);
            f.observe_removal(now);
        } else {
            f.solve();
        }
        auto settings = *get(f.repo.policy());
        settings.enabled = false;
        settings.dry_run = true;
        CHECK(f.service.configure(settings, admin(400), now));
        for (unsigned attempt = 0; attempt < 5; ++attempt) {
            auto ticket = *get(f.service.claim(id, now));
            const auto outcome = attempt % 2
                ? get(f.service.complete(get(f.service.admit(ticket, now)).ticket, {DeliveryOutcome::Retryable}, now))
                : get(f.service.defer(ticket, now)); // insufficient rights before dispatch
            CHECK(outcome == (attempt == 4 ? OutboxEffectState::Failed : OutboxEffectState::RetryableFailure));
            now += 1 << attempt;
        }
        CHECK(f.active().status == ChallengeStatus::ReviewRequired);
        CHECK(!get(f.service.claim(id, now)));
        CHECK(!f.service.set_trust(user, false, admin(401), now));
        const auto review = get(f.repo.recovery()).at(0);
        const auto action = remove ? mod::RecoveryAction::VerifiedRemoval : mod::RecoveryAction::VerifiedRestriction;
        auto stale = review;
        ++stale.work_revision;
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, stale, action, {88}, 1, now));
        stale = review;
        ++stale.token.value;
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, stale, action, {88}, 1, now));
        stale = review;
        --stale.challenge.policy.scope.chat.value;
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, stale, action, {88}, 1, now));
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, review, action, {}, 1, now));
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, review, action, {88}, 0, now));
        CHECK(mod::NewcomerVerificationService::resolve(f.repo, review, action, {88}, 42, now));
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, review, action, {88}, 42, now));
        const auto cleanup = f.admit(id, now);
        CHECK(cleanup.ticket.operation == (remove ? mod::Operation::Unban : mod::Operation::Restore));
        CHECK(get(f.service.complete(cleanup.ticket, {}, now)) == OutboxEffectState::UnknownOutcome);
        CHECK(!get(f.service.claim(id, now + 31)));
        const auto unresolved = get(f.repo.recovery()).at(0);
        CHECK(mod::NewcomerVerificationService::resolve(f.repo, unresolved, mod::RecoveryAction::VerifiedObsolete, {88}, 43, now + 31));
        CHECK(!get(f.repo.active(user)) && !get(f.repo.trust(user)));
        const auto log = get(f.repo.journal(0, 100));
        CHECK(log.back().evidence == 43 && log.back().actor == UserId{88});
        CHECK(log.back().event == mod::JournalEvent::VerifiedObsolete);
    }
}

void unknown_and_reentry()
{
    for (const bool ban : {false, true}) {
        imtg::InMemoryStorageBackend backend;
        Fixture f(backend);
        auto now = start;
        const auto id = ban ? f.begin(join(1, user, true))
                            : get(f.service.arrive(join(1), now)).challenge_id;
        if (ban) {
            now += 30;
            CHECK(f.service.expire(id, f.active().revision, now));
        }
        const auto first = f.admit(id, now);
        CHECK(get(f.service.complete(first.ticket, {}, now)) == OutboxEffectState::UnknownOutcome);
        const auto old = get(f.repo.recovery()).at(0);
        auto next = join(5, user, true);
        next.date = now + 1;
        CHECK(get(f.service.arrive(next, now + 1)).disposition == Disposition::ManualReview);
        CHECK(!get(f.service.claim(id, now + 1)));
        auto current = get(f.repo.recovery()).at(0);
        CHECK(current.challenge.obsolete && current.challenge.id == id);
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, old, mod::RecoveryAction::VerifiedObsolete, {77}, 6, now + 1));
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, current, mod::RecoveryAction::VerifiedRemoval, {77}, 7, now + 1));
        CHECK(mod::NewcomerVerificationService::resolve(f.repo, current, mod::RecoveryAction::VerifiedObsolete, {77}, 8, now + 1));
        CHECK(!get(f.repo.active(user)));
        CHECK(get(f.service.arrive(next, now + 2)).disposition == Disposition::Duplicate);
    }
}

void delayed_completion()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = get(f.service.arrive(join(), start)).challenge_id;
    const auto send = f.admit(id);
    auto next = join(5, user, true);
    next.date = start + 1;
    CHECK(get(f.service.arrive(next, start + 1)).manual_review);
    const auto entry = get(f.repo.recovery()).at(0);
    CHECK(entry.challenge.obsolete && entry.challenge.status == ChallengeStatus::UnknownOutcome);
    auto resolve = [&] {
        return mod::NewcomerVerificationService::resolve(f.repo, entry,
            mod::RecoveryAction::VerifiedObsolete, {77}, 6, start + 45);
    };
    // Retired locally, lease expired, but the client has not returned yet.
    CHECK(!resolve());
    auto other = send.ticket;
    ++other.revision;
    CHECK(!f.service.complete(other, {}, start + 45));
    CHECK(!resolve());
    CHECK(get(f.repo.active(user)));
    const auto late = f.service.complete(send.ticket, {DeliveryOutcome::Confirmed, contact, 51}, start + 45);
    CHECK(!late && late.error().code == imtg::ErrorCode::StorageStaleClaim);
    CHECK(resolve());
    CHECK(!get(f.repo.active(user)));
}

void own_approval()
{
    imtg::InMemoryStorageBackend backend;
    auto settings = policy();
    settings.verification_mode = mod::VerificationMode::Both;
    settings.trust_ttl = 0;
    settings.window_seconds = 1;
    Fixture f(backend, true, settings);
    const auto id = f.begin();
    f.solve();
    auto approval = f.admit(id);
    CHECK(approval.ticket.operation == mod::Operation::Approve);
    f.confirm(approval, start + 1);
    CHECK(!get(f.repo.trust(user)) && !get(f.repo.active(user)));

    // Delivery and notification clocks need not fall in the same second.
    Fixture restarted(backend, false);
    restarted.random.draws = 200;
    CHECK(restarted.service.maintain(start + 3, 8));
    auto member = join(200, user, true);
    member.date += 2;
    auto message = member;
    ++message.update_id;
    for (auto event : {member, message, member, message}) {
        const auto result = get(restarted.service.arrive(event, start + 3));
        CHECK(result.disposition == Disposition::Duplicate);
        CHECK(!get(restarted.repo.active(user)) && !get(restarted.repo.trust(user)));
    }
    CHECK(restarted.service.depart(202, scope.chat, join().subject, {}, start + 4, start + 4));
    auto fresh = join(203, user, true);
    fresh.date += 4;
    CHECK(get(restarted.service.arrive(fresh, start + 4)).disposition == Disposition::Planned);
    CHECK(restarted.active().id != id);

    // Neither an immediate departure nor a distinct request can inherit
    // a still-pending approval. A missing notification must not grant trust.
    for (bool depart : {false, true}) {
        imtg::InMemoryStorageBackend fresh_backend;
        Fixture g(fresh_backend, true, settings);
        const auto initial = g.begin();
        g.solve();
        g.confirm(g.admit(initial));
        if (depart) CHECK(g.service.depart(300, scope.chat, join().subject, {}, start, start));
        CHECK(get(g.service.arrive(join(301, user, depart), start)).disposition == Disposition::Planned);
        CHECK(g.active().id != initial && !get(g.repo.trust(user)));
    }
}

void membership_generations()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin(join(1, user, true));
    const auto old_query = f.query();
    CHECK(get(f.service.arrive(join(2, user, true), start)).challenge_id == id);
    CHECK(f.service.expire(id, f.active().revision, start + 30));
    const auto old = *get(f.service.claim(id, start + 30));
    auto left = join().subject;
    CHECK(!f.service.depart(3, {-88}, left, {}, start + 31, start + 31));
    CHECK(get(f.service.depart(3, scope.chat, left, {}, start + 31, start + 31)).disposition == Disposition::Departed);
    CHECK(get(f.service.depart(3, scope.chat, left, {}, start + 31, start + 31)).disposition == Disposition::Duplicate);
    CHECK(!f.service.admit(old, start + 31));
    auto next = join(4, user, true);
    next.date = start + 32;
    const auto fresh = get(f.service.arrive(next, start + 32));
    CHECK(!fresh.challenge_id.empty() && fresh.challenge_id != id);
    CHECK(f.click(old_query, start + 32).disposition == Disposition::Stale);
    CHECK(!f.service.admit(old, start + 32));
    CHECK(f.active().source_update_id == 4 && f.active().status == ChallengeStatus::RestrictionPlanned);

    imtg::InMemoryStorageBackend other;
    Fixture g(other);
    const auto request = g.begin();
    const auto stale = g.query();
    CHECK(get(g.service.arrive(join(2, user, true), start)).disposition == Disposition::Overridden);
    CHECK(!get(g.repo.active(user)) && !get(g.service.claim(request, start)));
    CHECK(g.click(stale).disposition == Disposition::Stale);
    CHECK(get(g.service.arrive(join(3, user, true), start)).disposition == Disposition::Duplicate);
    CHECK(!get(g.repo.active(user)));
    CHECK(g.service.depart(4, scope.chat, left, {}, start, start));
    CHECK(get(g.service.arrive(join(5, user, true), start)).disposition == Disposition::Planned);
    CHECK(get(g.repo.active(user))->source_update_id == 5);
}

void reset_and_expiry()
{
    for (const bool russian : {false, true}) {
        imtg::InMemoryStorageBackend backend;
        auto settings = policy();
        settings.allow_reset = true;
        settings.locale = russian ? mod::Locale::Russian : mod::Locale::English;
        settings.enabled_challenge_types = russian ? mod::Presets::Word : mod::Presets::Digits;
        Fixture f(backend, true, settings);
        const auto id = f.begin();
        CHECK(f.click(f.query(false)).disposition == Disposition::Progress);
        f.confirm(f.admit(id));
        f.advance();
        const auto before = f.active();
        const auto prompt = f.renderer.prompt(before);
        CHECK(prompt.find(russian ? "Набрано: К" : "Entered: 1") != std::string::npos);
        CHECK(prompt.find(russian ? "Осталось попыток: 2" : "Attempts left: 2") != std::string::npos);
        auto reset = f.query();
        reset.data = get(f.renderer.keyboard(before)).inline_keyboard.back().front().callback_data;
        auto forged = reset;
        forged.data.back() = forged.data.back() == '0' ? '1' : '0';
        CHECK(f.click(forged).disposition == Disposition::Invalid);
        CHECK(f.click(reset, start + 2).disposition == Disposition::Reset);
        const auto after = f.active();
        CHECK(after.puzzle.attempts == 1 && after.puzzle.progress == 0);
        CHECK(after.puzzle.generation == before.puzzle.generation + 1);
        CHECK(after.expires_at == before.expires_at && after.displayed_at == before.displayed_at);
        f.confirm(f.admit(id, start + 3), start + 4);
        CHECK(f.click(reset, start + 5).disposition == Disposition::Invalid);
        CHECK(f.active().expires_at == before.expires_at);
    }
}

void slow_delivery()
{
    for (const bool post : {true, false}) {
        for (const bool retry : {true, false}) {
            imtg::InMemoryStorageBackend backend;
            Fixture f(backend);
            const auto id = get(f.service.arrive(join(1, user, post), start)).challenge_id;
            if (post) f.confirm(f.admit(id), start + 5);
            auto send = f.admit(id, start + 6);
            if (retry) {
                CHECK(f.service.complete(send.ticket, {DeliveryOutcome::Retryable, {}, 0, 40}, start + 7));
                CHECK(get(f.service.maintain(start + 30, 2)).expired == 1);
            } else {
                f.confirm(send, start + 19);
                const auto edit = f.admit(id, start + 21);
                f.confirm(edit, start + 31);
            }
            if (post) {
                const auto cleanup = f.admit(id, start + 32);
                CHECK(cleanup.ticket.operation == mod::Operation::Restore);
                f.confirm(cleanup, start + 32);
            }
            CHECK(!get(f.repo.active(user)) && !get(f.service.claim(id, start + 50)));
            const auto record = *get(f.repo.challenge(id));
            CHECK(record.status == (post ? ChallengeStatus::Restored : ChallengeStatus::Undelivered));
            CHECK(!record.displayed_at && !record.grant_trust);
        }
    }
}

void replay_window_and_capacity()
{
    auto settings = policy();
    settings.overload = mod::OverloadPolicy::ManualReview;
    settings.max_active_challenges = 1;
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend, true, settings);
    const auto first = get(f.service.arrive(join(100), start));
    CHECK(first.disposition == Disposition::Planned);
    auto denied = join(102, {99}, true);
    auto decision = get(f.service.arrive(denied, start));
    CHECK(decision.manual_review && decision.disposition == Disposition::AtCapacity);
    CHECK(get(f.service.skip(101, {99}, start)).disposition == Disposition::Ignored);
    CHECK(get(f.service.skip(101, {99}, start)).disposition == Disposition::Duplicate);
    CHECK(f.service.set_trust(user, false, admin(103), start));
    CHECK(get(f.service.arrive(denied, start)).disposition == Disposition::Duplicate);
    const auto counters = get(f.repo.counters());
    CHECK(counters.at_capacity == 1 && counters.unprotected == 1 && counters.manual_reviews == 1);
    CHECK(get(f.service.skip(2150, {101}, start)).disposition == Disposition::Ignored);
    const auto stale = f.service.arrive(denied, start);
    CHECK(!stale && stale.error().code == imtg::ErrorCode::ExpiredAction);
    CHECK(!get(f.repo.active(denied.user.id)));
    auto reset = join(3, {99});
    reset.date = start + 7 * 86400;
    CHECK(get(f.service.arrive(reset, reset.date)).disposition == Disposition::Planned);
    CHECK(get(f.service.arrive(reset, reset.date)).disposition == Disposition::Duplicate);
}

void retention_and_review()
{
    imtg::InMemoryStorageBackend backend;
    auto p = policy();
    p.trust_ttl = p.window_seconds = 10;
    p.max_challenges_per_user_window = 1;
    Fixture f(backend, true, p);
    const auto id = f.begin();
    f.solve();
    f.confirm(f.admit(id));
    f.confirm(f.admit("#" + id));
    const auto uncertain = get(f.service.arrive(join(2, {111}), start)).challenge_id;
    CHECK(f.service.complete(f.admit(uncertain).ticket, {}, start));
    const auto later = start + 86401;
    for (unsigned page = 0; page < 6; ++page) CHECK(f.service.maintain(later, 1));
    CHECK(!get(f.repo.challenge(id)) && !get(f.repo.trust(user)));
    CHECK(get(f.repo.recovery()).size() == 1);
    CHECK(get(f.repo.active({111}))->status == ChallengeStatus::UnknownOutcome);
    auto next = join(501);
    next.date = later;
    CHECK(get(f.service.arrive(next, later)).disposition == Disposition::Planned);
    CHECK(f.service.set_trust(user, true, admin(502), later));
    CHECK(get(f.repo.trust(user))->trusted);
}

void commitment_evidence()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin(join(1, user, true));
    CHECK(f.service.expire(id, f.active().revision, start + 30));
    const auto ban = f.admit(id, start + 30);
    backend.set_failure_injection({false, false, false, true});
    const auto lost = f.service.complete(ban.ticket, {DeliveryOutcome::Confirmed}, start + 31);
    CHECK(!lost && lost.error().code == imtg::ErrorCode::StorageUnknownCommit);
    CHECK(!get(f.service.claim(id, start + 32)));
    CHECK(f.active().status == ChallengeStatus::UnbanPlanned);
    CHECK(f.active().last_confirmed == mod::Operation::Ban);
    auto external = join().subject;
    external.status = data::MemberStatus::Kicked;
    external.until_date = f.active().removal_until;
    CHECK(get(f.service.depart(400, scope.chat, external, {77}, start + 32, start + 32)).manual_review);
    CHECK(!get(f.service.claim(id, start + 33)));
    CHECK(!mod::NewcomerVerificationService::resolve(f.repo, get(f.repo.recovery()).at(0), mod::RecoveryAction::VerifiedRemoval, {77}, 6, start + 33));
    CHECK(!get(f.repo.trust(user)));
}

void backlog(imtg::IStorageBackend& backend, unsigned count)
{
    auto settings = policy();
    settings.max_active_challenges = count;
    Fixture f(backend, true, settings);
    std::vector<std::string> ids;
    for (unsigned i = 0; i != count; ++i) {
        ids.push_back(get(f.service.arrive(join(i + 1, {2000 + i}), start)).challenge_id);
    }
    const auto now = start + 35;
    std::uint64_t cursor{};
    std::size_t expired{};
    do {
        const auto page = get(f.service.maintain(now, 8, cursor));
        CHECK(page.examined <= 8 && page.ready.empty());
        expired += page.expired;
        cursor = page.next_user;
    } while (cursor && expired < count);
    CHECK(expired == count);
    for (const auto& id : ids) {
        const auto record = get(f.repo.challenge(id));
        CHECK(record && record->status == ChallengeStatus::Undelivered && !record->displayed_at);
        CHECK(!get(f.service.claim(id, now)));
    }
}

void bounded_answers()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    data::CallbackQuery query;
    query.from.id = user;
    for (int i = 0; i < 258; ++i) {
        query.id = std::to_string(i + 1);
        const auto answer = get(f.service.callback(1 + i, query, start));
        CHECK(answer.answer_id.empty() == (i >= 256));
    }
    CHECK(get(f.repo.counters()).answers_dropped == 2);
    const auto first = *get(f.service.claim("!1", start));
    f.confirm(get(f.service.admit(first, start)));
    const auto replacement = get(f.service.callback(259, query, start));
    CHECK(!replacement.answer_id.empty() && !f.service.admit(first, start));
    CHECK(get(f.service.maintain(start + 13, 256)).ready.empty());
    CHECK(!get(f.service.claim(replacement.answer_id, start + 13)));
}

#ifdef IMTG_TEST_MDBX
void flood_measurement()
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    imtg::MdbxStorageConfig config;
    config.path = (std::filesystem::current_path() / ("guardian-disk-" + std::to_string(stamp))).string();
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    auto backend = get(imtg::MdbxStorageBackend::open(config));
    auto p = policy();
    p.max_active_challenges = 1;
    Fixture f(*backend, true, p);
    CHECK(f.service.arrive(join(1), start));
    for (unsigned batch = 0; batch < 4; ++batch) {
        const auto began = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 1024; ++i) {
            const unsigned id = batch * 1024 + i + 2;
            CHECK(get(f.service.arrive(join(id, {id + 100}, true), start)).disposition
                == Disposition::AtCapacity);
        }
        const auto elapsed = std::chrono::steady_clock::now() - began;
        const auto lost = get(f.repo.counters()).unprotected;
        CHECK(lost == 1024 * (batch + 1));
        std::cout << "unprotected=" << lost << " file=" << std::filesystem::file_size(config.path)
                  << " us=" << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << '\n';
    }
    CHECK(backend->close());
    std::filesystem::remove(config.path);
}

void reopen_compensation()
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    imtg::MdbxStorageConfig config;
    config.path = (std::filesystem::current_path() / ("guardian-comp-" + std::to_string(stamp))).string();
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    std::string id;
    {
        auto backend = get(imtg::MdbxStorageBackend::open(config));
        Fixture f(*backend);
        id = f.begin(join(1, user, true));
        CHECK(f.service.expire(id, f.active().revision, start + 30));
        const auto ban = f.admit(id, start + 30);
        CHECK(std::get<data::BanChatMember>(ban.request).until_date == start + 330);
        f.confirm(ban, start + 30);
        CHECK(backend->close());
    }
    {
        auto backend = get(imtg::MdbxStorageBackend::open(config));
        Fixture f(*backend, false);
        f.update = 140;
        const auto unverified = get(f.repo.recovery()).at(0);
        CHECK(unverified.challenge.last_confirmed == mod::Operation::Ban);
        CHECK(!mod::NewcomerVerificationService::resolve(f.repo, unverified, mod::RecoveryAction::VerifiedRestriction, {77}, 1, start + 31));
        f.observe_removal(start + 31);
        auto unban = f.admit(id, start + 31);
        CHECK(f.service.complete(unban.ticket, {DeliveryOutcome::Rejected}, start + 32));
        CHECK(backend->close());
    }
    {
        auto backend = get(imtg::MdbxStorageBackend::open(config));
        Fixture f(*backend, false);
        CHECK(get(f.service.arrive(join(1, user, true), start + 33)).disposition == Disposition::Duplicate);
        auto review = get(f.repo.recovery()).at(0);
        CHECK(review.challenge.status == ChallengeStatus::ReviewRequired);
        CHECK(!get(f.service.claim(id, start + 33)));
        CHECK(mod::NewcomerVerificationService::resolve(f.repo, review, mod::RecoveryAction::VerifiedRemoval, {77}, 82, start + 33));
        f.confirm(f.admit(id, start + 34), start + 34);
        CHECK(!get(f.repo.active(user)) && get(f.repo.recovery()).empty());
        CHECK(backend->close());
    }
    std::filesystem::remove(config.path);
}
#endif

void preserve_compensation_backoff()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = f.begin(join(1, user, true));
    f.solve();
    auto claim = *get(f.service.claim(id, start));
    CHECK(f.service.defer(claim, start, 21));
    CHECK(f.service.set_trust(user, false, admin(501), start));
    CHECK(!get(f.service.claim(id, start + 20)));
    auto retry = *get(f.service.claim(id, start + 21));
    CHECK(retry.token.value > claim.token.value && retry.operation == mod::Operation::Restore);
}

void corrupt_record()
{
    for (const bool corrupt_schema : {true, false}) {
        imtg::InMemoryStorageBackend backend;
        Fixture f(backend);
        const auto id = f.begin();
        const auto name = std::string("GM1:91:-77:") + (corrupt_schema ? "policy" : "challenge:" + id);
        auto tx = get(imtg::UnitOfWork::begin(backend, imtg::TransactionMode::ReadWrite));
        auto row = *get(tx.transaction()->read("event_journal", name));
        if (corrupt_schema) {
            row.value.insert(row.value.size() - 1, ",0"); // unknown shape
        } else {
            const auto deadline = row.value.find(std::to_string(start + 30));
            CHECK(deadline != std::string::npos);
            row.value.replace(deadline, 10, std::to_string(start + 31)); // inconsistent first-display interval
        }
        CHECK(tx.transaction()->write("event_journal", name, row.value, row.revision));
        CHECK(tx.commit().outcome == imtg::CommitOutcome::Committed);
        const auto decision = f.service.maintain(start + 32, 1);
        CHECK(!decision && decision.error().code == imtg::ErrorCode::StorageSerializationFailure);
        CHECK(!get(f.service.claim(id, start + 32)));
    }
}

void intake_budget()
{
    auto settings = policy();
    settings.overload = mod::OverloadPolicy::ManualReview;
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend, true, settings);
    CHECK(!get(f.repo.processed(100, user, start)));
    CHECK(!get(f.repo.processed(100, user, start)));
    CHECK(f.service.skip(100, user, start));
    for (unsigned id = 9; id < 108; ++id) {
        auto arrival = join(100, {id}, true);
        arrival.bot = {};
        arrival.subject = {};
        arrival.preflight_limited = true;
        CHECK(!get(f.repo.processed(100, {id}, start)));
        const auto decision = get(f.service.arrive(arrival, start));
        CHECK(decision.manual_review && decision.disposition == Disposition::AtCapacity);
        CHECK(get(f.repo.processed(100, {id}, start)));
        CHECK(get(f.service.arrive(join(100, {id}, true), start)).disposition == Disposition::Duplicate);
        CHECK(!get(f.repo.active({id})));
    }
    const auto counts = get(f.repo.counters());
    CHECK(counts.unprotected == 99 && counts.at_capacity == 99 && counts.manual_reviews == 99);
    CHECK(!f.repo.processed(100, {108}, start));
    CHECK(!get(f.repo.processed(99, {9}, start)));
    CHECK(get(f.repo.processed(100, user, start)));
    CHECK(!get(f.repo.processed(100, {9}, start + 7 * 86400)));
    CHECK(get(f.repo.processed(100, {9}, start)));
    CHECK(f.service.skip(2150, {9}, start));
    CHECK(!f.repo.processed(100, {9}, start));
}

void inconsistent_recovery()
{
    imtg::InMemoryStorageBackend backend;
    Fixture f(backend);
    const auto id = get(f.service.arrive(join(), start)).challenge_id;
    CHECK(f.service.complete(f.admit(id).ticket, {}, start));
    auto evidence = get(f.repo.recovery()).at(0);
    const auto key = "GM1:91:-77:work:" + id;
    auto tx = get(imtg::UnitOfWork::begin(backend, imtg::TransactionMode::ReadWrite));
    auto row = *get(tx.transaction()->read("outbox", key));
    const auto revision = row.value.find(',', row.value.find(',') + 1) + 1;
    CHECK(evidence.challenge.revision > 1 && row.value.at(revision) != '1');
    row.value.replace(revision, row.value.find(',', revision) - revision, "1");
    CHECK(tx.transaction()->write("outbox", key, row.value, row.revision));
    CHECK(tx.commit().outcome == imtg::CommitOutcome::Committed);
    ++evidence.work_revision;
    const auto entries = f.repo.recovery();
    CHECK(!entries && entries.error().code == imtg::ErrorCode::StorageSerializationFailure);
    CHECK(!mod::NewcomerVerificationService::resolve(f.repo, evidence,
        mod::RecoveryAction::VerifiedObsolete, {77}, 88, start + 1));
    CHECK(f.active().status == ChallengeStatus::UnknownOutcome);
}

void measure_repository()
{
    imtg::InMemoryStorageBackend backend;
    auto p = policy();
    p.max_active_challenges = 64;
    Fixture f(backend, true, p);
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    for (unsigned i = 0; i < 64; ++i) {
        CHECK(get(f.service.arrive(join(i + 1, UserId{2000 + i}), start)).disposition == Disposition::Planned);
    }
    const auto t1 = Clock::now();
    for (int i = 0; i != 10; ++i) CHECK(get(f.service.maintain(start + 1, 64)).ready.size() == 64);
    const auto t2 = Clock::now();
    const auto before = backend.record_count();
    for (unsigned i = 0; i != 1000; ++i) {
        CHECK(get(f.service.arrive(join(1000 + i, UserId{4000 + i}, true), start + 2)).disposition
              == Disposition::AtCapacity);
    }
    const auto t3 = Clock::now();
    auto us = [](Clock::duration d) { return std::chrono::duration_cast<std::chrono::microseconds>(d).count(); };
    std::cout << "create64=" << us(t1-t0) << " maintain10=" << us(t2-t1)
              << " overflow1000=" << us(t3-t2) << " records=" << before << "/" << backend.record_count() << '\n';
}

} // namespace

int main(int argc, char** argv)
{
#ifdef IMTG_TEST_MDBX
    if (argc == 2 && std::string_view(argv[1]) == "--measure-disk") {
        flood_measurement();
        return 0;
    }
#endif
    if (argc == 2 && std::string_view(argv[1]) == "--backlog") {
        bounded_answers();
        for (auto count : {64U, 256U}) {
            imtg::InMemoryStorageBackend memory;
            backlog(memory, count);
        }
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--measure") {
        for (int pass = 0; pass < 4; ++pass) measure_repository();
        return 0;
    }
    int failures = 0;
    for (auto scenario : {replay_decisions, rejected_compensation, different_request, delayed_display, auxiliary_fairness}) {
        try {
            scenario();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            ++failures;
        }
    }
    if (failures) return failures;
    full_retry_budget_and_override();
    unknown_and_reentry();
    delayed_completion();
    own_approval();
    membership_generations();
    reset_and_expiry();
    slow_delivery();
    replay_window_and_capacity();
    retention_and_review();
    commitment_evidence();
    preserve_compensation_backoff();
    corrupt_record();
    intake_budget();
    inconsistent_recovery();
    callbacks_and_trust();
    permissions_and_word();
    external_override();
    duplicate_after_override();
    changed_policy_and_close_deadline();
    unknown_and_retries();
    preflight_retry();
    scheduler_yield();
    sanction_and_fences();
    last_click_versus_expiry();
    storage_faults();
#ifdef IMTG_TEST_MDBX
    reopen();
    reopen_compensation();
#endif
    rights_bounds_and_admin();
}
