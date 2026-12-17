// A local HTTP server that answers `count` requests with one canned response
// and keeps each raw request for inspection.
#pragma once

#include <boost/asio.hpp>

#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace koipy::test {

class CannedServer {
public:
    CannedServer(std::string reply, int count)
        : acceptor_(io_, {boost::asio::ip::make_address("127.0.0.1"), 0}), reply_(std::move(reply)) {
        thread_ = std::thread([this, count] {
            for (int i = 0; i < count; ++i) {
                boost::asio::ip::tcp::socket socket(io_);
                boost::system::error_code ec;
                acceptor_.accept(socket, ec);
                if (ec) return;
                std::string request;
                boost::asio::read_until(socket, boost::asio::dynamic_buffer(request), "\r\n\r\n", ec);
                // Read a declared body too, so the request is complete.
                const auto header_end = request.find("\r\n\r\n");
                const auto cl = request.find("Content-Length: ");
                if (header_end != std::string::npos && cl != std::string::npos && cl < header_end) {
                    const auto want = std::stoul(request.substr(cl + 16)) + header_end + 4;
                    if (request.size() < want)
                        boost::asio::read(socket, boost::asio::dynamic_buffer(request),
                                          boost::asio::transfer_exactly(want - request.size()), ec);
                }
                {
                    std::lock_guard lock(mu_);
                    requests_.push_back(request);
                }
                boost::asio::write(socket, boost::asio::buffer(reply_), ec);
                socket.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
            }
        });
    }
    ~CannedServer() { thread_.join(); }

    std::string url(std::string_view path = "/") const {
        return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + std::string(path);
    }
    std::vector<std::string> requests() const {
        std::lock_guard lock(mu_);
        return requests_;
    }

    static std::string response(std::string_view status, std::string_view content_type, std::string_view body,
                                std::string_view extra_headers = "") {
        std::string out = "HTTP/1.1 " + std::string(status) + "\r\n";
        if (!content_type.empty()) out += "Content-Type: " + std::string(content_type) + "\r\n";
        out += std::string(extra_headers);
        out += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
        return out + std::string(body);
    }

private:
    boost::asio::io_context io_;
    boost::asio::ip::tcp::acceptor acceptor_;
    std::string reply_;
    std::thread thread_;
    mutable std::mutex mu_;
    std::vector<std::string> requests_;
};

}  // namespace koipy::test
