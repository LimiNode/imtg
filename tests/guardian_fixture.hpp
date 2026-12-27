#ifndef IMTG_TEST_GUARDIAN_FIXTURE_HPP
#define IMTG_TEST_GUARDIAN_FIXTURE_HPP

#include <imtg/moderation.hpp>
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace guardian_test {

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

inline mod::ModerationPolicyRecord policy()
{
    mod::ModerationPolicyRecord result;
    result.scope = scope;
    result.enabled = true;
    result.dry_run = false;
    return result;
}

inline mod::Administrator admin(std::int64_t update)
{
    data::ChatMember actor;
    actor.user = {{77}, false, "owner"};
    actor.status = data::MemberStatus::Administrator;
    actor.can_invite_users = actor.can_restrict_members = true;
    return {update, scope, actor};
}

inline mod::Arrival join(std::int64_t id = 1, UserId subject = user, bool post = false)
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

} // namespace guardian_test

#endif // IMTG_TEST_GUARDIAN_FIXTURE_HPP
