#ifndef IMTG_MODERATION_HPP
#define IMTG_MODERATION_HPP

/// \file imtg/moderation.hpp
/// \brief Optional imtg::moderation verification, storage and delivery boundary.
/// \details Enabled separately from HTTP, Kurlyk and MDBX. No worker is created.

#include <imtg/core.hpp>
#include <imtg/storage.hpp>
#include <imtg/reconciliation.hpp>
#include <imtg/telegram/data.hpp>

#include "moderation/Records.hpp"
#include "moderation/Challenge.hpp"
#include "moderation/VerificationRepository.hpp"
#include "moderation/NewcomerVerificationService.hpp"

#endif
