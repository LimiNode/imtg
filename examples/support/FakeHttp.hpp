#ifndef IMTG_EXAMPLES_FAKE_HTTP_HPP
#define IMTG_EXAMPLES_FAKE_HTTP_HPP

#include "bot.hpp"

#include <deque>
#include <utility>

namespace example {

// Ordered, single-update fixtures only. Retain the method and form, never the URL.
struct FakeHttp final : net::IHttpTransport {
    std::deque<net::HttpExchange> replies;
    std::vector<std::pair<std::string, std::string>> calls;

    void accept(const std::string& result)
    {
        replies.push_back({net::HttpResponse{200, {}, R"({"ok":true,"result":)" + result + "}"}, {}, true});
    }

    void lose()
    {
        replies.push_back({{}, net::HttpFailureKind::Network, true});
    }

    net::HttpExchange execute(const net::HttpRequest& request, const net::CancellationToken&) noexcept override
    {
        calls.emplace_back(request.url.substr(request.url.rfind('/') + 1), request.body);
        if (replies.empty()) return {{}, net::HttpFailureKind::Network, false};
        auto reply = std::move(replies.front());
        replies.pop_front();
        return reply;
    }
};

} // namespace example

#endif
