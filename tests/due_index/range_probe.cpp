#include <mdbx_containers/KeyValueTable.hpp>

#include <filesystem>
#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    using Table = mdbxc::KeyValueTable<std::string, std::string>;
    if (argc != 3 || std::filesystem::exists(argv[1])) return 2;
    const std::string mode(argv[2]);
    if (mode != "cold" && mode != "count") return 2;
    mdbxc::Config config;
    config.pathname = std::filesystem::absolute(argv[1]).string();
    config.max_dbs = 8;
    config.no_subdir = true;
    const auto connection = mdbxc::Connection::create(config);
    {
        auto create = connection->transaction(mdbxc::TransactionMode::WRITABLE);
        Table::create_only(connection, "probe", create, {{"a", "1"}, {"b", "2"}});
        create.commit();
    }
    {
        auto attach = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        auto table = Table::open_existing(connection, "probe", attach);
        attach.commit();
        auto reader = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        if (mode == "count" && table.count(reader) != 2) return 3;
        mdbxc::ReadBudget budget({64, 64, 1, 128, 2});
        const auto status = table.for_each_range_view("b", "z", budget,
            [](mdbxc::MappedBytes k, mdbxc::MappedBytes v) {
                return k.size == 1 && *k.data == 'b' && v.size == 1 && *v.data == '2';
            }, reader);
        if (status != mdbxc::ReadStatus::Complete || budget.usage().records != 1) return 4;
        reader.commit();
    }
    connection->disconnect();
    std::filesystem::remove(config.pathname);
    std::cout << mode << ": complete, one record\n";
}
