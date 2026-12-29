#include "Queue.hpp"
#include "database.hpp"

#include <imtg/telegram_transport/KurlykHttpTransport.hpp>

#include <array>
#include <cstdlib>
#include <iostream>

int main(int argc, char** argv)
try {
    using namespace std::chrono_literals;
    namespace net = example::net;
    const std::string_view command = argc > 1 ? argv[1] : "";
    const bool send = command == "run" && argc == 2;
    if (!send && !(command == "enqueue" && argc == 5) && !(command == "status" && argc == 3)) {
        std::cerr << "notification-bot enqueue ID USER UNIX_SECONDS | status ID | run\n";
        return 2;
    }
    auto config = example::settings(send);
    const char* path = std::getenv("IMTG_TEST_DATABASE");
    if (!config || !path) {
        std::cerr << "notification.configuration_invalid\n";
        return 2;
    }
    imtg::SystemClock clock;
    if (command != "enqueue" && !std::filesystem::is_regular_file(std::filesystem::u8path(path))) {
        std::cerr << "notification.queue_missing: enqueue an event first\n";
        return 2;
    }
    auto db = example::open_store(path, *config, "notification:1");
    notification::Queue queue(*config, *db, clock);
    bool clean = true;
    if (command == "enqueue") {
        std::array<char, 1026> text{};
        std::cin.getline(text.data(), text.size());
        example::require(!std::cin.fail());
        const auto size = std::cin.gcount() - (std::cin.eof() ? 0 : 1);
        const notification::Event event{argv[2], {notification::number(argv[3])},
            notification::number(argv[4]), std::string(text.data(), static_cast<std::size_t>(size))};
        std::cout << (queue.enqueue(event) ? "queued" : "duplicate") << '\n';
    } else if (command == "status") {
        const auto item = queue.inspect(argv[2]);
        std::cout << notification::name(item.state) << " attempts=" << item.attempts << '\n';
    } else {
        example::Network network;
        net::KurlykHttpTransport http;
        net::TelegramBotApi api(std::move(config->token), http);
        if (!example::identify(api, config->bot, false)) {
            std::cerr << "notification.identity_unconfirmed\n";
            clean = false;
        }
        while (clean && !example::stopping()) {
            const auto outcome = queue.turn(api);
            if (outcome) {
                std::cout << notification::name(*outcome) << std::endl;
                if (*outcome == imtg::OutboxEffectState::UnknownOutcome) clean = false;
            }
            if (clean) example::wait_for(1s);
        }
    }
    return db->close() && clean ? 0 : 1;
} catch (...) {
    std::cerr << "notification.refused: check scope, event and storage before retry\n";
    return 1;
}
