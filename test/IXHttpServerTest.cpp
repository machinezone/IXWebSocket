/*
 *  IXSocketTest.cpp
 *  Author: Benjamin Sergeant
 *  Copyright (c) 2019 Machine Zone. All rights reserved.
 */

#include <atomic>
#include <catch_amalgamated.hpp>
#include <iostream>
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXGzipCodec.h>
#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXHttpServer.h>

using namespace ix;

TEST_CASE("http server", "[httpd]")
{
    SECTION("Connect to a local HTTP server")
    {
        int port = getFreePort();
        ix::HttpServer server(port, "127.0.0.1");

        auto res = server.listen();
        REQUIRE(res.first);
        server.start();

        HttpClient httpClient;
        WebSocketHttpHeaders headers;

        std::string url("http://127.0.0.1:");
        url += std::to_string(port);
        url += "/data/foo.txt";
        auto args = httpClient.createRequest(url);

        args->extraHeaders = headers;
        args->connectTimeout = 60;
        args->transferTimeout = 60;
        args->followRedirects = true;
        args->maxRedirects = 10;
        args->verbose = true;
        args->compress = true;
        args->logger = [](const std::string& msg) { std::cout << msg; };
        args->onProgressCallback = [](int current, int total) -> bool
        {
            std::cerr << "\r"
                      << "Downloaded " << current << " bytes out of " << total;
            return true;
        };

        auto response = httpClient.get(url, args);

        for (auto it : response->headers)
        {
            std::cerr << it.first << ": " << it.second << std::endl;
        }

        std::cerr << "Upload size: " << response->uploadSize << std::endl;
        std::cerr << "Download size: " << response->downloadSize << std::endl;
        std::cerr << "Status: " << response->statusCode << std::endl;
        std::cerr << "Error message: " << response->errorMsg << std::endl;

        REQUIRE(response->errorCode == HttpErrorCode::Ok);
        REQUIRE(response->statusCode == 200);
#ifdef IXWEBSOCKET_USE_ZLIB
        REQUIRE(response->headers["Accept-Encoding"] == "gzip");
        REQUIRE(response->headers["Content-Encoding"] == "gzip");
#else
        REQUIRE(response->headers["Accept-Encoding"].empty());
        REQUIRE(response->headers["Content-Encoding"].empty());
#endif

        server.stop();
    }

    SECTION("Posting plain text data to a local HTTP server")
    {
        int port = getFreePort();
        ix::HttpServer server(port, "127.0.0.1");

        server.setOnConnectionCallback(
            [](HttpRequestPtr request, std::shared_ptr<ConnectionState>) -> HttpResponsePtr
            {
                if (request->method == "POST")
                {
                    return std::make_shared<HttpResponse>(
                        200, "OK", HttpErrorCode::Ok, WebSocketHttpHeaders(), request->body);
                }

                return std::make_shared<HttpResponse>(400, "BAD REQUEST");
            });

        auto res = server.listen();
        REQUIRE(res.first);
        server.start();

        HttpClient httpClient;
        WebSocketHttpHeaders headers;
        headers["Content-Type"] = "text/plain";

        std::string url("http://127.0.0.1:");
        url += std::to_string(port);
        auto args = httpClient.createRequest(url);

        args->extraHeaders = headers;
        args->connectTimeout = 60;
        args->transferTimeout = 60;
        args->verbose = true;
        args->logger = [](const std::string& msg) { std::cout << msg; };
        args->body = "Hello World!";

        auto response = httpClient.post(url, args->body, args);

        std::cerr << "Status: " << response->statusCode << std::endl;
        std::cerr << "Error message: " << response->errorMsg << std::endl;
        std::cerr << "Body: " << response->body << std::endl;

        REQUIRE(response->errorCode == HttpErrorCode::Ok);
        REQUIRE(response->statusCode == 200);
        REQUIRE(response->body == args->body);

        server.stop();
    }
}

TEST_CASE("http server redirection", "[httpd_redirect]")
{
    SECTION(
        "Connect to a local HTTP server, with redirection enabled, but we do not follow redirects")
    {
        int port = getFreePort();
        ix::HttpServer server(port, "127.0.0.1");
        const std::string targetUrl("http://127.0.0.1:1/not-followed");
        server.makeRedirectServer(targetUrl);

        auto res = server.listen();
        REQUIRE(res.first);
        server.start();

        HttpClient httpClient;
        WebSocketHttpHeaders headers;

        std::string url("http://127.0.0.1:");
        url += std::to_string(port);
        url += "/data/foo.txt";
        auto args = httpClient.createRequest(url);

        args->extraHeaders = headers;
        args->connectTimeout = 60;
        args->transferTimeout = 60;
        args->followRedirects = false; // we dont want to follow redirect during testing
        args->maxRedirects = 10;
        args->verbose = true;
        args->compress = true;
        args->logger = [](const std::string& msg) { std::cout << msg; };
        args->onProgressCallback = [](int current, int total) -> bool
        {
            std::cerr << "\r"
                      << "Downloaded " << current << " bytes out of " << total;
            return true;
        };

        auto response = httpClient.get(url, args);

        for (auto it : response->headers)
        {
            std::cerr << it.first << ": " << it.second << std::endl;
        }

        std::cerr << "Upload size: " << response->uploadSize << std::endl;
        std::cerr << "Download size: " << response->downloadSize << std::endl;
        std::cerr << "Status: " << response->statusCode << std::endl;
        std::cerr << "Error message: " << response->errorMsg << std::endl;

        REQUIRE(response->errorCode == HttpErrorCode::Ok);
        REQUIRE(response->statusCode == 301);
        REQUIRE(response->headers["Location"] == targetUrl);

        server.stop();
    }

    SECTION("Connect to a local HTTP server, with redirection enabled, but we do follow redirects")
    {
        ix::HttpServer target(getFreePort(), "127.0.0.1");
        const std::string expectedBody("local redirect target");
        target.setOnConnectionCallback(
            [expectedBody](HttpRequestPtr request,
                           std::shared_ptr<ConnectionState>) -> HttpResponsePtr
            {
                if (request->uri != "/redirect-target")
                {
                    return std::make_shared<HttpResponse>(404, "NOT FOUND");
                }
                return std::make_shared<HttpResponse>(
                    200, "OK", HttpErrorCode::Ok, WebSocketHttpHeaders(), expectedBody);
            });
        REQUIRE(target.listen().first);
        target.start();

        int port = getFreePort();
        ix::HttpServer server(port, "127.0.0.1");
        server.makeRedirectServer("http://127.0.0.1:" + std::to_string(target.getPort()) +
                                  "/redirect-target");

        auto res = server.listen();
        REQUIRE(res.first);
        server.start();

        HttpClient httpClient;
        WebSocketHttpHeaders headers;

        std::string url("http://127.0.0.1:");
        url += std::to_string(port);
        url += "/data/foo.txt";
        auto args = httpClient.createRequest(url);

        args->extraHeaders = headers;
        args->connectTimeout = 60;
        args->transferTimeout = 60;
        args->followRedirects = true;
        args->maxRedirects = 10;
        args->verbose = true;
        args->compress = true;
        args->logger = [](const std::string& msg) { std::cout << msg; };
        args->onProgressCallback = [](int current, int total) -> bool
        {
            std::cerr << "\r"
                      << "Downloaded " << current << " bytes out of " << total;
            return true;
        };

        auto response = httpClient.get(url, args);

        for (auto it : response->headers)
        {
            std::cerr << it.first << ": " << it.second << std::endl;
        }

        std::cerr << "Upload size: " << response->uploadSize << std::endl;
        std::cerr << "Download size: " << response->downloadSize << std::endl;
        std::cerr << "Status: " << response->statusCode << std::endl;
        std::cerr << "Error message: " << response->errorMsg << std::endl;

        REQUIRE(response->errorCode == HttpErrorCode::Ok);
        REQUIRE(response->statusCode == 200);
        REQUIRE(response->body == expectedBody);

        server.stop();
        target.stop();
    }
}

#ifdef IXWEBSOCKET_USE_ZLIB
TEST_CASE("http server rejects oversized gzip request bodies with 413", "[httpd][gzip]")
{
    int port = getFreePort();
    ix::HttpServer server(port, "127.0.0.1");
    REQUIRE(server.getMaxDecompressedBodySize() == Http::kDefaultMaxDecompressedBodySize);
    server.setMaxDecompressedBodySize(4096);

    std::atomic<int> callbackCalls(0);
    server.setOnConnectionCallback(
        [&callbackCalls](HttpRequestPtr request,
                         std::shared_ptr<ConnectionState>) -> HttpResponsePtr
        {
            ++callbackCalls;
            return std::make_shared<HttpResponse>(
                200, "OK", HttpErrorCode::Ok, WebSocketHttpHeaders(), request->body);
        });

    REQUIRE(server.listen().first);
    server.start();

    const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/upload";
    HttpClient httpClient;

    SECTION("Oversized gzip body returns 413 before invoking callback")
    {
        const std::string bombPayload(1024 * 1024, '\0');
        const std::string compressedBomb = gzipCompress(bombPayload);
        REQUIRE(compressedBomb.size() < 4096);

        auto args = httpClient.createRequest(url);
        args->extraHeaders["Content-Encoding"] = "gzip";
        args->connectTimeout = 10;
        args->transferTimeout = 10;

        auto response = httpClient.post(url, compressedBomb, args);
        REQUIRE(response->errorCode == HttpErrorCode::Ok);
        CHECK(response->statusCode == 413);
        CHECK(callbackCalls.load() == 0);
    }

    SECTION("Gzip body within limit succeeds")
    {
        const std::string smallPayload(2048, 'z');
        const std::string compressedSmall = gzipCompress(smallPayload);

        auto args = httpClient.createRequest(url);
        args->extraHeaders["Content-Encoding"] = "gzip";
        args->connectTimeout = 10;
        args->transferTimeout = 10;

        auto response = httpClient.post(url, compressedSmall, args);
        REQUIRE(response->errorCode == HttpErrorCode::Ok);
        CHECK(response->statusCode == 200);
        CHECK(response->body == smallPayload);
        CHECK(callbackCalls.load() == 1);
    }

    server.stop();
}
#endif
