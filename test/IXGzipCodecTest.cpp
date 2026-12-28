/*
 *  IXGzipCodecTest.cpp
 *  Copyright (c) 2026 Machine Zone, Inc. All rights reserved.
 */
#include <catch_amalgamated.hpp>
#include <ixwebsocket/IXGzipCodec.h>

TEST_CASE("Gzip decoding requires a complete stream", "[gzip]")
{
    const std::string body = GENERATE(std::string(), std::string("hello"), std::string(32768, 'x'));
    const std::string encoded = ix::gzipCompress(body);
    REQUIRE_FALSE(encoded.empty());
    for (size_t length = 0; length < encoded.size(); ++length)
    {
        CAPTURE(length, encoded.size());
        std::string decoded;
        CHECK_FALSE(ix::gzipDecompress(encoded.substr(0, length), decoded));
    }
    std::string decoded;
    REQUIRE(ix::gzipDecompress(encoded, decoded));
    CHECK(decoded == body);
}

TEST_CASE("Gzip decoding checks integrity and preserves append behavior", "[gzip]")
{
    const std::string body("hello\0world", 11);
    auto encoded = ix::gzipCompress(body);
    std::string decoded = "prefix";
    REQUIRE(ix::gzipDecompress(encoded, decoded));
    CHECK(decoded == "prefix" + body);
    encoded[encoded.size() - 8] ^= 1;
    decoded.clear();
    CHECK_FALSE(ix::gzipDecompress(encoded, decoded));
}

TEST_CASE("Gzip decoding enforces maxOutputSize and preserves prefix on rejection", "[gzip]")
{
    const std::string body(1024 * 1024, '\0');
    const std::string encoded = ix::gzipCompress(body);
    REQUIRE(encoded.size() < 4096);

    SECTION("Rejects stream exceeding maxOutputSize")
    {
        std::string decoded = "prefix:";
        bool limitExceeded = false;
        CHECK_FALSE(ix::gzipDecompress(encoded, decoded, 65536, &limitExceeded));
        CHECK(limitExceeded);
        CHECK(decoded == "prefix:");
    }

    SECTION("Accepts stream at exact maxOutputSize boundary")
    {
        const std::string exactBody(32768, 'a');
        const std::string exactEncoded = ix::gzipCompress(exactBody);
        std::string decoded = "prefix:";
        bool limitExceeded = true;
        REQUIRE(ix::gzipDecompress(exactEncoded, decoded, exactBody.size(), &limitExceeded));
        CHECK_FALSE(limitExceeded);
        CHECK(decoded == "prefix:" + exactBody);

        decoded = "prefix:";
        CHECK_FALSE(
            ix::gzipDecompress(exactEncoded, decoded, exactBody.size() - 1, &limitExceeded));
        CHECK(limitExceeded);
        CHECK(decoded == "prefix:");
    }

    SECTION("Zero maxOutputSize means unlimited")
    {
        std::string decoded;
        bool limitExceeded = true;
        REQUIRE(ix::gzipDecompress(encoded, decoded, 0, &limitExceeded));
        CHECK_FALSE(limitExceeded);
        CHECK(decoded == body);
    }
}
