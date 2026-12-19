// Ported from utils/src/collector/download.rs tests, plus loopback checks.
#include "koipy/collector/download.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>

#include <unistd.h>

#include "support/canned_server.hpp"

using koipy::collector::CollectorError;
using koipy::collector::Download;
using koipy::collector::InvalidUrlError;
using koipy::test::CannedServer;
namespace fs = std::filesystem;

namespace {

fs::path fresh_dir(const std::string& name) {
    auto dir = fs::temp_directory_path() / ("koipy-download-" + name + "-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST(Download, EmptyUrlIsRejected) {
    Download downloader(std::nullopt, std::nullopt, "out.bin");
    EXPECT_THROW(downloader.download_common(std::string(), std::nullopt), InvalidUrlError);
    EXPECT_THROW(Download().download_common(), InvalidUrlError);
}

TEST(Download, SavenameDefaultHasTimestampShape) {
    Download downloader;
    EXPECT_EQ(downloader.savename.rfind("download-", 0), 0u);
    EXPECT_EQ(downloader.savename.size(), std::string("download-2026-10-08T19-30-00").size());
}

TEST(Download, WritesTheBodyAndReturnsThePath) {
    CannedServer server(CannedServer::response("200 OK", "application/octet-stream", "hello file"), 1);
    const auto dir = fresh_dir("ok");
    Download downloader(server.url("/f.bin"), dir.string(), "/out.bin");
    const auto path = downloader.download_common();
    EXPECT_EQ(path, dir.string() + "/out.bin");
    EXPECT_EQ(slurp(path), "hello file");
    const auto requests = server.requests();
    ASSERT_EQ(requests.size(), 1u);
    EXPECT_NE(requests[0].find("GET /f.bin "), std::string::npos);
    EXPECT_NE(requests[0].find("User-Agent: " + koipy::collector::default_ua()), std::string::npos);
    fs::remove_all(dir);
}

TEST(Download, ArgumentsOverrideTheStoredSettings) {
    CannedServer server(CannedServer::response("200 OK", "text/plain", ""), 1);
    const auto dir = fresh_dir("args");
    Download downloader(std::string("http://127.0.0.1:1/unused"), std::string("/nonexistent-dir"), "empty.txt");
    const auto path = downloader.download(server.url("/e"), dir.string() + "/");
    EXPECT_EQ(path, dir.string() + "/empty.txt");
    EXPECT_TRUE(fs::exists(path));
    EXPECT_EQ(slurp(path), "");
    fs::remove_all(dir);
}

TEST(Download, NotFoundNamesTheUrl) {
    CannedServer server(CannedServer::response("404 Not Found", "text/plain", "missing"), 1);
    const auto dir = fresh_dir("404");
    Download downloader(server.url("/gone"), dir.string(), "x");
    try {
        downloader.download_common();
        FAIL() << "expected an error";
    } catch (const CollectorError& e) {
        EXPECT_EQ(std::string(e.what()), "Resources not found: 404==>\t" + server.url("/gone"));
    }
    EXPECT_FALSE(fs::exists(dir / "x"));
    fs::remove_all(dir);
}

TEST(Download, OtherErrorStatusIsReported) {
    CannedServer server(CannedServer::response("500 Internal Server Error", "text/plain", "boom"), 1);
    const auto dir = fresh_dir("500");
    Download downloader(server.url("/"), dir.string(), "x");
    try {
        downloader.download_common();
        FAIL() << "expected an error";
    } catch (const CollectorError& e) {
        EXPECT_EQ(std::string(e.what()), "Error Status:500");
    }
    EXPECT_FALSE(fs::exists(dir / "x"));
    fs::remove_all(dir);
}

TEST(Download, UnwritableDestinationFails) {
    CannedServer server(CannedServer::response("200 OK", "text/plain", "data"), 1);
    Download downloader(server.url("/"), std::string("/nonexistent-koipy-dir/sub"), "x");
    try {
        downloader.download_common();
        FAIL() << "expected an error";
    } catch (const CollectorError& e) {
        EXPECT_EQ(std::string(e.what()).rfind("Download failed: ", 0), 0u) << e.what();
    }
}
