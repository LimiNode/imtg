# ADR 0017: Bounded durable discovery by effective deadline

**Status:** Proposed for M2e. The first implementation slice is outbox only.
**Owners:** storage and reconciliation maintainers. Refines [ADR 0005](0005-m2c-render-intent-reconciliation.md).

## Problem and boundary

An exclusive ID cursor bounds one transaction but not the number of short
writers needed to discover ten ready effects after a million inactive rows.
[Experiment #60](https://github.com/LimiNode/imtg/blob/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/docs/research/due-index-selection.md)
measured 977 writer turns in that case. Its intercepted scan, single-page
adapter and timing ratios are not a production implementation or an SLO.
Guardian has its own bounded active records and does not depend on M2e.

## Decision

Use two fixed, rebuildable projections beside the six canonical DBIs. The
first indexed profile prepares both but populates **only** `outbox_due`.
Activation of `render_intents_due` needs a separately reviewed profile and
migration. Continue to use the existing transaction, a single connection,
prepared tables, short writer turns and the current delivery state machine.
Do not start a scheduler, open a table per bot or hold a writer during I/O.

The [storage contract](../contracts/DUE_INDEX.md) owns the binary order,
cursor, admission, integrity and recovery protocol. Storage applies the
projection to **every** canonical mutation, including raw storage writes
and repeated changes in one transaction. Reconciliation owns interpretation
of the envelope. A fixed, stateless projection bound when selecting the
profile lets both backends use the same validated decoder. No user hook,
native cursor or DBI is part of the application interface. The reference
backend may still take an O(N) snapshot; only selection is being optimized.

A deadline orders **inspection**, not necessarily transmission. The
projection is not a second source of truth. A missing row is invisible to
a forward lookup; there must be a separate bounded reverse check. Neither
an empty page nor a matching revision proves authorization.

## Alternatives and costs

- A full canonical scan on every poll makes discovery depend on terminal
  history. Keep ID scans in D2 and for offline verification, not as silent
  fallback on indexed failures.
- A heap per process is not transactional across restart or competing
  claimers. A second durable payload or lease duplicates fencing state.
- Putting revisions in the key would force needless moves. Retaining IMR1
  tombstones for old positions would make traversal cost grow with renewals.
- The extra write, validation and larger keys can lose to an early ID hit.
  Measure sparse and dense populations, churn, restart and rebuild separately.
  Reject an ID that does not fit; never truncate it or rely on a hash.

## Rollout

Fresh creation and exclusive offline conversion are distinct operations.
Qualify crash boundaries, corruption controls and physical costs before
operational acceptance. The render slice follows independent acceptance
of outbox; application and live-service acceptance are separate decisions.
