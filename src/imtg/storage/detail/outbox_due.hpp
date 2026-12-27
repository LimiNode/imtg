#ifndef IMTG_STORAGE_DETAIL_OUTBOX_DUE_HPP
#define IMTG_STORAGE_DETAIL_OUTBOX_DUE_HPP

// Private to the two storage implementations, after the storage entry point.
namespace imtg::detail {

struct DueChange {
    std::optional<StorageBytes> erase;
    std::optional<StorageBytes> put;
};

Result<DueChange> plan_due_change(ITransaction& transaction, const OutboxDueIndex& index,
                                  std::string_view id, std::optional<std::string_view> before,
                                  StorageRevision observed, std::optional<std::string_view> after,
                                  StorageRevision revision);

} // namespace imtg::detail

#endif
