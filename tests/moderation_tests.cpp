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
        CHECK(request.text.empty() == (result.disposition != Disposition::Foreign));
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
    CHECK(get(f.service.arrive(join(2), start)).challenge_id == id);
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
    CHECK(f.active().expires_at == start + 300);
    auto lease = get(f.service.claim(late.challenge_id, start + 295));
    CHECK(lease && !f.service.admit(*lease, start + 300));
    CHECK(get(f.service.maintain(start + 300, 1)).expired == 1);
    auto decline = f.admit(late.challenge_id, start + 300);
    CHECK(std::holds_alternative<data::DeclineChatJoinRequest>(decline.request));
    CHECK(get(f.service.complete(decline.ticket, {DeliveryOutcome::Rejected}, start + 301))
          == OutboxEffectState::Failed);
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
    CHECK(f.active().status == ChallengeStatus::DeclinePlanned);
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
    f.confirm(ban);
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

} // namespace

int main()
{
    callbacks_and_trust();
    permissions_and_word();
    external_override();
    duplicate_after_override();
    changed_policy_and_close_deadline();
    unknown_and_retries();
    preflight_retry();
    sanction_and_fences();
    last_click_versus_expiry();
    storage_faults();
#ifdef IMTG_TEST_MDBX
    reopen();
#endif
    rights_bounds_and_admin();
}
