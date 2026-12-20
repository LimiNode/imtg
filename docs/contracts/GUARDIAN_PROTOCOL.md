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
| Chat | Chat | decode | nonzero 52-bit signed id, known type | nested | updates | no profile / permissions inference |
| ChatMember / getChatMember | ChatMember, GetChatMember | both | six statuses, requested user; explicit admin rights and complete restricted snapshot | POST | members | invite/restrict/delete, presence, until_date; no titles |
| ChatMemberUpdated | ChatMemberUpdated | decode | actor, date, old/new same subject | getUpdates | updates | no invite link metadata |
| ChatJoinRequest | ChatJoinRequest | decode | chat, from, date, user_chat_id | getUpdates | updates | ordinary only; query_id requires another protocol |
| Message | Message | decode | identity, date, sender when present, bounded list | getUpdates | updates | text/new_chat_members; media-only unsupported; sender_chat cannot authorize commands |
| CallbackQuery | CallbackQuery | decode | from, id, chat_instance, message XOR inline ID and data XOR game | getUpdates | updates | inaccessible/inline/game can be answered, never authorize guardian clicks |
| InlineKeyboardMarkup | InlineKeyboardMarkup | encode | bounded rows/buttons, callback_data 1–64 bytes | nested | methods | callback buttons only |
| getUpdates | GetUpdates, Update | both | nonnegative offset, 1–100 limit, finite timeout, ascending IDs and bounded batch | POST | polling | chat_join_request, chat_member, callback_query, message; other kinds explicitly unsupported |
| sendMessage / editMessageText / editMessageReplyMarkup | SendMessage, EditMessageText, EditMessageReplyMarkup | both | positive result message, expected chat and edit ID | POST | methods | plain text, callback keyboard; no inline edits |
| answerCallbackQuery | AnswerCallbackQuery | both | bounded id, optional text, true result | POST | methods | no game launch |
| approveChatJoinRequest / declineChatJoinRequest | ApproveChatJoinRequest, DeclineChatJoinRequest | both | numeric chat/user, true result | POST | methods | no request query protocol |
| restrictChatMember | RestrictChatMember | both | independent flags, nonnegative until_date, true result | POST | members | lift via all true; previous restrictions restored explicitly |
| banChatMember / unbanChatMember | BanChatMember, UnbanChatMember | both | chat/user, true result | POST | methods | permanent ban; unban only_if_banned |
| deleteMessage | DeleteMessage | both | chat and positive message number, true result | POST | methods | single message only |

Tests: `tests/guardian_protocol_tests.cpp` and `tests/telegram_transport_tests.cpp`.
All requests use the same receive-limited HTTP adapter, form bounds, duplicate
key and depth checks. Malformed supported data fails the batch rather than
acknowledging a guess. No automatic retries of mutating methods.
Telegram permissions, [five-minute private contact](https://core.telegram.org/bots/api#chatjoinrequest)
and [restriction deadline rules](https://core.telegram.org/bots/api#restrictchatmember)
are checked again at the application boundary. Numeric identity, never
display name or username, is authoritative.
