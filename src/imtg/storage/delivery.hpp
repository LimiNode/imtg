#ifndef IMTG_STORAGE_DELIVERY_HPP
#define IMTG_STORAGE_DELIVERY_HPP

/// \file imtg/storage/delivery.hpp
/// \brief Standalone claim and dispatch states for transactional work, independent of UI and transport.

#include <cstdint>

namespace imtg {

/// \brief Monotonic fencing token for one durable work row.
struct ClaimToken {
    std::uint64_t value{}; ///< Persisted token value; zero means never claimed.

    /// \brief Compares two fencing tokens.
    /// \param left First token.
    /// \param right Second token.
    /// \return `true` when both token values match.
    friend bool operator==(ClaimToken left, ClaimToken right) noexcept
    {
        return left.value == right.value;
    }
    /// \brief Checks whether two fencing tokens differ.
    /// \param left First token.
    /// \param right Second token.
    /// \return `true` when token values differ.
    friend bool operator!=(ClaimToken left, ClaimToken right) noexcept
    {
        return !(left == right);
    }
};

/// \brief Durable lifecycle state of one externally observable effect.
enum class OutboxEffectState : std::uint8_t {
    Pending, ///< No active delivery claim exists.
    ClaimedBeforeDispatch, ///< A worker owns a live claim before transport admission.
    DispatchAdmitted, ///< The pre-dispatch boundary was committed before transport.
    Succeeded, ///< External success was confirmed.
    RetryableFailure, ///< The adapter proved that the request was not accepted.
    UnknownOutcome, ///< The external result is ambiguous; blind retry is forbidden.
    Failed, ///< A terminal non-retryable outcome was recorded.
    Superseded, ///< A newer effect replaced this effect under an explicit policy.
};

/// \brief Common lease decision; a candidate still needs its domain-specific checks.
enum class DeliveryEligibility { Wait, Claim, Quarantine };

/// \brief Separates expiring pre-dispatch ownership from a lost dispatch admission.
/// \param state Authoritative lifecycle state.
/// \param due True when the next permitted claim time has arrived.
/// \param lease_live True while the current lease has not expired.
/// \return Never permits a second dispatch on unknown evidence.
[[nodiscard]] constexpr DeliveryEligibility delivery_eligibility(
    OutboxEffectState state, bool due, bool lease_live) noexcept
{
    if (state == OutboxEffectState::DispatchAdmitted) {
        return lease_live ? DeliveryEligibility::Wait : DeliveryEligibility::Quarantine;
    }
    const bool claimable = state == OutboxEffectState::Pending
        || state == OutboxEffectState::RetryableFailure
        || (state == OutboxEffectState::ClaimedBeforeDispatch && !lease_live);
    return due && claimable ? DeliveryEligibility::Claim : DeliveryEligibility::Wait;
}

} // namespace imtg

#endif
