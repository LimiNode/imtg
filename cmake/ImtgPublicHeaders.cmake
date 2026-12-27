# Supported installed entry points; implementation-only headers are never glob-installed.
# Installed components are narrow public contracts as well as umbrella contents.
set(IMTG_PRIVATE_HEADERS
    imtg/storage/detail/outbox_due.hpp
    imtg/telegram_transport/detail/guardian_codec.hpp
    imtg/moderation/detail/Database.hpp
    imtg/moderation/detail/puzzle.hpp
    imtg/moderation/detail/transitions.hpp)
set(IMTG_MODERATION_PUBLIC_HEADERS
    imtg/moderation.hpp
    imtg/moderation/records.hpp
    imtg/moderation/challenge.hpp
    imtg/moderation/VerificationRepository.hpp
    imtg/moderation/NewcomerVerificationService.hpp)
set(IMTG_SOURCE_ONLY_HEADERS imtg/storage/mdbx_storage.hpp)
set(IMTG_CORE_PUBLIC_HEADERS
    imtg/actions.hpp
    imtg/actions/ActionCommand.hpp
    imtg/actions/ActionContext.hpp
    imtg/actions/ActionHandle.hpp
    imtg/actions/ActionRegistry.hpp
    imtg/actions/PayloadCodec.hpp
    imtg/actions/actions.hpp
    imtg/actions/registry.hpp
    imtg/actions/token.hpp
    imtg/core.hpp
    imtg/core/clock.hpp
    imtg/core/core.hpp
    imtg/core/identifiers.hpp
    imtg/core/result.hpp
    imtg/reconciliation.hpp
    imtg/reconciliation/outbox.hpp
    imtg/runtime.hpp
    imtg/runtime/reference_runtime.hpp
    imtg/runtime/runtime.hpp
    imtg/sessions.hpp
    imtg/sessions/fsm.hpp
    imtg/sessions/render_intents.hpp
    imtg/sessions/session.hpp
    imtg/storage.hpp
    imtg/storage/delivery.hpp
    imtg/storage/storage.hpp
    imtg/storage/time_encoding.hpp
    imtg/ui.hpp
    imtg/ui/tree.hpp
    imtg/ui/ui.hpp)

set(IMTG_COMMERCE_PUBLIC_HEADERS
    imtg/commerce.hpp
    imtg/commerce/PaymentPolicy.hpp
    imtg/commerce/PaymentProvider.hpp
    imtg/commerce/PaymentRecords.hpp
    imtg/commerce/PaymentServices.hpp
    imtg/commerce/PaymentTransaction.hpp
    imtg/commerce/PaymentTypes.hpp)

set(IMTG_TELEGRAM_PUBLIC_HEADERS
    imtg/telegram.hpp
    imtg/telegram/data.hpp
    imtg/telegram/data/types.hpp
    imtg/telegram/data/requests.hpp
    imtg/telegram/UpdateRouter.hpp)

set(IMTG_TELEGRAM_TRANSPORT_PUBLIC_HEADERS
    imtg/telegram_transport.hpp
    imtg/telegram_transport/LongPoller.hpp
    imtg/telegram_transport/TelegramBotApi.hpp)

set(IMTG_TELEGRAM_KURLYK_PUBLIC_HEADERS
    imtg/telegram_transport/KurlykHttpTransport.hpp)

# Ownership is declared, not inferred from counting C++ declarations. Other
# entries are domain umbrellas or collective headers and use snake_case.
set(IMTG_PRIMARY_TYPE_HEADERS
    imtg/moderation/detail/Database.hpp imtg/moderation/VerificationRepository.hpp
    imtg/moderation/NewcomerVerificationService.hpp
    imtg/actions/ActionCommand.hpp imtg/actions/ActionContext.hpp
    imtg/actions/ActionHandle.hpp imtg/actions/ActionRegistry.hpp
    imtg/actions/PayloadCodec.hpp imtg/commerce/PaymentPolicy.hpp
    imtg/commerce/PaymentProvider.hpp imtg/commerce/PaymentTransaction.hpp
    imtg/telegram/UpdateRouter.hpp imtg/telegram_transport/LongPoller.hpp
    imtg/telegram_transport/TelegramBotApi.hpp imtg/telegram_transport/KurlykHttpTransport.hpp)
set(IMTG_LEGACY_COLLECTIVE_HEADERS
    imtg/commerce/PaymentTypes.hpp imtg/commerce/PaymentRecords.hpp
    imtg/commerce/PaymentServices.hpp)
