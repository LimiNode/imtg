# Guardian Bot API coverage

**Owner:** Telegram transport. **Status:** M3 protocol slice, offline only.
See [delivery](TELEGRAM_DELIVERY.md) and [ADR 0015](../adr/0015-guardian-polling.md).
Checked against the [Bot API](https://core.telegram.org/bots/api) on 2026-12-20.
This is a projection, not a general Bot API binding. Public types in
`imtg::telegram::data` are independent of JSON, HTTP, routing and the scheduler.
Normalized M3a router events remain separate. Only decoded values survive the call.

| Type / method | DTO | Codec | Validation | Transport | Offline test group | Supported fields / exclusions |
|---|---|---|---|---|---|---|
| User / BotFullInfo / getMe | User, GetMe | decode | positive 52-bit id, is_bot, first_name; getMe matches token prefix | POST | identity | username optional, no profile flags |
| getChat | GetChat, Chat | both | exact numeric ID and known type | POST | methods | no title, links or other profile fields |
| getWebhookInfo | GetWebhookInfo | both | string url, Boolean has_custom_certificate, nonnegative pending_update_count | POST | methods | expose only URL presence; missing evidence is not an inactive webhook |
| Chat | Chat | decode | nonzero 52-bit signed id, known type | nested | updates | no profile / permissions inference |
| ChatMember / getChatMember | ChatMember, GetChatMember | both | six statuses, requested user; explicit admin rights and complete restricted snapshot | POST | members | invite/restrict/delete, presence, until_date; no titles |
| ChatMemberUpdated | ChatMemberUpdated | decode | actor, date, old/new same subject | getUpdates | updates | no invite link metadata |
| ChatJoinRequest | ChatJoinRequest | decode | chat, from, date, user_chat_id | getUpdates | updates | ordinary only; query_id requires another protocol |
| Message | Message | decode | identity, date, sender when present, bounded list | getUpdates | updates | text/new_chat_members/left_chat_member; no media content; sender_chat cannot authorize commands |
| CallbackQuery | CallbackQuery | decode | from, id, chat_instance, message XOR inline ID and data XOR game | getUpdates | updates | retain message.from only for an accessible origin without sender_chat; inaccessible/inline/game can be answered, never authorize guardian clicks |
| InlineKeyboardMarkup | InlineKeyboardMarkup | encode | bounded rows/buttons, callback_data 1–64 bytes | nested | methods | callback buttons only |
| getUpdates | GetUpdates, Update | both | nonnegative offset, 1–100 limit, finite timeout, ascending IDs and bounded batch | POST | polling | chat_join_request, chat_member, callback_query, message; other kinds explicitly unsupported |
| sendMessage / editMessageText / editMessageReplyMarkup | SendMessage, EditMessageText, EditMessageReplyMarkup | both | positive result message, expected chat and edit ID | POST | methods | plain text, callback keyboard; no inline edits |
| answerCallbackQuery | AnswerCallbackQuery | both | bounded id, optional text, true result | POST | methods | no game launch |
| approveChatJoinRequest / declineChatJoinRequest | ApproveChatJoinRequest, DeclineChatJoinRequest | both | numeric chat/user, true result | POST | methods | no request query protocol |
| restrictChatMember | RestrictChatMember | both | independent flags, nonnegative until_date, true result | POST | members | lift via all true; previous restrictions restored explicitly |
| banChatMember / unbanChatMember | BanChatMember, UnbanChatMember | both | chat/user, nonnegative until_date, true result | POST | methods | [finite-window rules](https://core.telegram.org/bots/api#banchatmember) checked by the caller; unban only_if_banned |
| deleteMessage | DeleteMessage | both | chat and positive message number, true result | POST | methods | single message only |

Tests: `tests/guardian_protocol_tests.cpp` and `tests/telegram_transport_tests.cpp`.
All requests use the same receive-limited HTTP adapter, form bounds, duplicate
key and depth checks. No automatic retries of mutating methods.
Telegram permissions, [five-minute private contact](https://core.telegram.org/bots/api#chatjoinrequest)
and [restriction deadline rules](https://core.telegram.org/bots/api#restrictchatmember)
are checked again at the application boundary. Numeric identity, never
display name or username, is authoritative.

These are read-only probes. A valid empty webhook URL permits the polling
preflight to proceed, but cannot rule out another poller. Do not register
or remove a webhook, skip an event or reset pending updates on startup.
Appending these request alternatives and result fields requires rebuilding
consumers and updating any exhaustive visitors.

## Blocked reads

`PollReport::dispatch_time` is measured on the monotonic clock for a
nonempty decoded batch, including scheduling, local receipts and any handler
I/O. Empty reads and backoff have no sample. It is not Telegram queue time,
proof of remote ACK or a per-update metric for batches larger than one.

`GetUpdates` explicitly subscribes to a nonempty subset of the four supported
topics; the default is the Guardian profile. Adding a topic requires its
projection and completion tests. A subscription change does not filter old
queued updates. A valid message with no actionable fields is still a Message;
unknown update variants and urgent join queries are never silently consumed.

Validate all IDs before trusting any prefix. A malformed projection exposes
only the prefix and offending ID, not its payload. Across all keys, an earlier
gap wins over a later block. A blocked poller performs no HTTP until the owner
calls `resume()` to reread or `skip_blocked(id)` for that exact observed ID.
The latter is an explicit data-loss decision; record bot, ID and reason first.
It takes effect remotely only on the next getUpdates request. No guessed
offset, range skip or automatic skip is permitted.

An application handler can return `UpdateDecision::Committed`, `Retry` or
`Blocked`. A permanent domain barrier (e.g. missing replay evidence) is
reported as `BlockedReason::Application` with its verified update ID only
when all earlier updates succeeded. A prior retry, discard or overload
prevents skipping past the gap. A blocked key stops its own FIFO suffix;
unrelated keys may already have completed and must tolerate replay. Boolean
handlers still map true to committed and false to retry. Throwing does not
authorize a skip.

Oversized replies and unframed malformed responses halve the request limit
down to one (one call per turn with enforced backoff). If still unreadable,
the ID is unknown: stop, inspect the endpoint, correct the decoder or increase
the finite receive limit within an approved memory budget and restart at the
same offset. The blocked state is process-local; restarting without a higher
offset retries unconfirmed data, subject to Telegram's retention window.
