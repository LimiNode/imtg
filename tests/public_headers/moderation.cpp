#include <imtg/moderation.hpp>

int main()
{
    imtg::InMemoryStorageBackend backend;
    imtg::moderation::VerificationRepository repository(backend, {{1}, {-2}});
    imtg::moderation::SystemRandomSource random;
    imtg::moderation::SigningKey key{};
    if (!random.fill(key.data(), key.size())) {
        return 1;
    }
    imtg::moderation::ChallengeRenderer renderer(key);
    imtg::moderation::NewcomerVerificationService service(repository, random, renderer);
    imtg::moderation::ModerationPolicyRecord policy;
    policy.scope = repository.scope();
    policy.overload = imtg::moderation::OverloadPolicy::ManualReview;
    if (!service.configure(policy, {}, 1) || !repository.policy().value()) return 1;
    return service.skip(42, {11}, 1) && repository.counters().value().at_capacity == 0
        && repository.recovery().value().empty() ? 0 : 1;
}
