#pragma once

#include <imtg/reconciliation.hpp>
#include <imtg/storage/mdbx_storage.hpp>
#include <mdbx_containers/KeyValueTable.hpp>

#include <chrono>
#include <stdexcept>

namespace trial {

using Timer = std::chrono::steady_clock;
using Table = mdbxc::KeyValueTable<std::string, std::string>;

struct Stats {
    mdbxc::ReadUsage cursor{};
    mdbxc::ReadUsage point{};
    std::size_t domain_decodes{}, examined{}, writes{}, puts{}, drops{}, index_bytes{};
    Timer::time_point first{};
};

inline Stats stats;
inline bool indexed{};
inline imtg::ClockTime now{std::chrono::seconds{1700000000}};

inline void found()
{
    if (stats.first == Timer::time_point{}) stats.first = Timer::now();
}

inline void account(mdbxc::ReadUsage& total, const mdbxc::ReadUsage& part)
{
    total.records += part.records;
    total.bytes += part.bytes;
    total.probes += part.probes;
}

// Single-threaded only. Neither borrowed reference leaves the transaction.
struct View {
    Table& table;
    mdbxc::Transaction& txn;
    mdbxc::ReadBudget& budget;
};

struct Access {
    virtual View index(bool outbox) = 0;
protected:
    ~Access() = default;
};

imtg::Result<imtg::StorageScanPage> select(imtg::ITransaction&, std::string_view,
                                          std::string_view, std::size_t);
imtg::Result<imtg::StorageBytes> fixture_claim(const imtg::RenderIntentClaim&);

} // namespace trial
