/*
 *  IXHttpServer.h
 *  Author: Benjamin Sergeant
 *  Copyright (c) 2018 Machine Zone, Inc. All rights reserved.
 */

#pragma once

#include "IXHttp.h"
#include "IXWebSocket.h"
#include "IXWebSocketExport.h"
#include "IXWebSocketServer.h"
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility> // pair

namespace ix
{
    class HttpServer final : public WebSocketServer
    {
    public:
        using OnConnectionCallback =
            std::function<HttpResponsePtr(HttpRequestPtr, std::shared_ptr<ConnectionState>)>;

        HttpServer(int port = SocketServer::kDefaultPort,
                   const std::string& host = SocketServer::kDefaultHost,
                   int backlog = SocketServer::kDefaultTcpBacklog,
                   size_t maxConnections = SocketServer::kDefaultMaxConnections,
                   int addressFamily = SocketServer::kDefaultAddressFamily,
                   int timeoutSecs = HttpServer::kDefaultTimeoutSecs,
                   int handshakeTimeoutSecs = WebSocketServer::kDefaultHandShakeTimeoutSecs);

        void setOnConnectionCallback(const OnConnectionCallback& callback);

        // Configure before starting the server. An empty root selects the current directory.
        void setDocumentRoot(const std::string& documentRoot);

        // Maximum decompressed size in bytes for gzip HTTP request bodies.
        // Configure before starting the server; 0 means unlimited.
        void setMaxDecompressedBodySize(uint64_t bytes);
        uint64_t getMaxDecompressedBodySize() const;

        void makeRedirectServer(const std::string& redirectUrl);

        void makeDebugServer();

        int getTimeoutSecs();

    private:
        // Member variables
        OnConnectionCallback _onConnectionCallback;
        std::string _documentRoot = ".";

        IXWEBSOCKET_EXPORT const static int kDefaultTimeoutSecs;
        int _timeoutSecs;
        uint64_t _maxDecompressedBodySize = Http::kDefaultMaxDecompressedBodySize;

        // Methods
        virtual void handleConnection(std::unique_ptr<Socket>,
                                      std::shared_ptr<ConnectionState> connectionState) final;

        void setDefaultConnectionCallback();
    };
} // namespace ix
