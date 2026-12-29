/*
 *  IXSocketServer.cpp
 *  Author: Benjamin Sergeant
 *  Copyright (c) 2018 Machine Zone, Inc. All rights reserved.
 */

#include "IXSocketServer.h"

#include "IXNetSystem.h"
#include "IXSelectInterrupt.h"
#include "IXSelectInterruptFactory.h"
#include "IXSetThreadName.h"
#include "IXSocket.h"
#include "IXSocketConnect.h"
#include "IXSocketFactory.h"
#ifdef IXWEBSOCKET_USE_NETWORK_FRAMEWORK
#include "IXSocketNetwork.h"
#endif
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace ix
{
    const int SocketServer::kDefaultPort(8080);
    const std::string SocketServer::kDefaultHost("127.0.0.1");
    const int SocketServer::kDefaultTcpBacklog(5);
    const size_t SocketServer::kDefaultMaxConnections(128);
    const int SocketServer::kDefaultAddressFamily(AF_INET);

    SocketServer::SocketServer(
        int port, const std::string& host, int backlog, size_t maxConnections, int addressFamily)
        : _port(port)
        , _host(host)
        , _backlog(backlog)
        , _maxConnections(maxConnections)
        , _addressFamily(addressFamily)
        , _serverFd(-1)
        , _stop(false)
        , _stopGc(false)
        , _connectionStateFactory(&ConnectionState::createConnectionState)
        , _acceptSelectInterrupt(createSelectInterrupt())
    {
    }

    SocketServer::~SocketServer()
    {
        stop();
    }

    void SocketServer::setLogCallback(const LogCallback& callback)
    {
        std::lock_guard<std::mutex> lock(_logMutex);
        _logCallback = callback;
    }

    void SocketServer::logError(const std::string& str)
    {
        std::lock_guard<std::mutex> lock(_logMutex);
        if (_logCallback)
        {
            _logCallback(LogLevel::Error, str);
            return;
        }
        fprintf(stderr, "%s\n", str.c_str());
    }

    void SocketServer::logInfo(const std::string& str)
    {
        std::lock_guard<std::mutex> lock(_logMutex);
        if (_logCallback)
        {
            _logCallback(LogLevel::Info, str);
            return;
        }
        fprintf(stdout, "%s\n", str.c_str());
    }

    bool SocketServer::isListening() const
    {
#ifdef IXWEBSOCKET_USE_NETWORK_FRAMEWORK
        if (_networkListener)
        {
            return true;
        }
#endif
        return _serverFd != -1 || _thread.joinable();
    }

    bool SocketServer::setPort(int port)
    {
        if (isListening() || port < 0 || port > 65535)
        {
            return false;
        }
        _port = port;
        return true;
    }

    bool SocketServer::setHost(const std::string& host)
    {
        if (isListening())
        {
            return false;
        }
        _host = host;
        return true;
    }

    std::pair<bool, std::string> SocketServer::listen()
    {
        if (isListening())
        {
            return std::make_pair(false, "SocketServer is already listening; call stop() first");
        }

        // A failed listen or a previous stop may leave an initialized/signaled
        // interrupt. Each new listener needs its own clean interrupt.
        _acceptSelectInterrupt = createSelectInterrupt();
        std::string acceptSelectInterruptInitErrorMsg;
        if (!_acceptSelectInterrupt->init(acceptSelectInterruptInitErrorMsg))
        {
            return std::make_pair(false,
                                  "SocketServer::listen() error in SelectInterrupt::init: " +
                                      acceptSelectInterruptInitErrorMsg);
        }

        if (_addressFamily != AF_INET && _addressFamily != AF_INET6)
        {
            return std::make_pair(false,
                                  "SocketServer::listen() AF_INET and AF_INET6 are currently the "
                                  "only supported address families");
        }

#ifdef IXWEBSOCKET_USE_NETWORK_FRAMEWORK
        if (_socketTLSOptions.tls)
        {
            _networkListener.reset(new SocketNetworkListener());
            std::string error;
            bool success = _networkListener->listen(
                _host, _port, _addressFamily, _maxConnections, _socketTLSOptions, error);
            if (!success)
            {
                _networkListener.reset();
            }
            return std::make_pair(success, error);
        }
#endif
        // Get a socket for accepting connections.
        if ((_serverFd = socket(_addressFamily, SOCK_STREAM, 0)) < 0)
        {
            return std::make_pair(false,
                                  "SocketServer::listen() error creating socket): " +
                                      std::string(strerror(Socket::getErrno())));
        }

        if (_closeOnExec)
        {
            if (!Socket::setCloseOnExec(_serverFd))
            {
                const int err {Socket::getErrno()};
                Socket::closeSocket(_serverFd);
                _serverFd = -1;
                return std::make_pair(false,
                                      "SocketServer::listen() error setting close on exec: " +
                                          std::string(strerror(err)));
            }
        }

        // Make that socket reusable. (allow restarting this server at will)
        int enable = 1;
        if (setsockopt(_serverFd, SOL_SOCKET, SO_REUSEADDR, (char*) &enable, sizeof(enable)) < 0)
        {
            const int err {Socket::getErrno()};
            Socket::closeSocket(_serverFd);
            _serverFd = -1;
            return std::make_pair(
                false,
                "SocketServer::listen() error calling setsockopt(SO_REUSEADDR) at address " +
                    _host + ":" + std::to_string(_port) + " : " + std::string(strerror(err)));
        }

        if (_addressFamily == AF_INET)
        {
            struct sockaddr_in server;
            memset(&server, '\0', sizeof(server));
            server.sin_family = _addressFamily;
            server.sin_port = htons(_port);

            if (ix::inet_pton(_addressFamily, _host.c_str(), &server.sin_addr.s_addr) <= 0)
            {
                const int err {Socket::getErrno()};
                Socket::closeSocket(_serverFd);
                _serverFd = -1;
                return std::make_pair(false,
                                      "SocketServer::listen() error calling inet_pton at address " +
                                          _host + ":" + std::to_string(_port) + " : " +
                                          std::string(strerror(err)));
            }

            // Bind the socket to the server address.
            if (bind(_serverFd, (struct sockaddr*) &server, sizeof(server)) < 0)
            {
                const int err {Socket::getErrno()};
                Socket::closeSocket(_serverFd);
                _serverFd = -1;
                return std::make_pair(false,
                                      "SocketServer::listen() error calling bind at address " +
                                          _host + ":" + std::to_string(_port) + " : " +
                                          std::string(strerror(err)));
            }
        }
        else // AF_INET6
        {
            struct sockaddr_in6 server;
            memset(&server, '\0', sizeof(server));
            server.sin6_family = _addressFamily;
            server.sin6_port = htons(_port);

            if (ix::inet_pton(_addressFamily, _host.c_str(), &server.sin6_addr) <= 0)
            {
                const int err {Socket::getErrno()};
                Socket::closeSocket(_serverFd);
                _serverFd = -1;
                return std::make_pair(false,
                                      "SocketServer::listen() error calling inet_pton at address " +
                                          _host + ":" + std::to_string(_port) + " : " +
                                          std::string(strerror(err)));
            }

            // Bind the socket to the server address.
            if (bind(_serverFd, (struct sockaddr*) &server, sizeof(server)) < 0)
            {
                const int err {Socket::getErrno()};
                Socket::closeSocket(_serverFd);
                _serverFd = -1;
                return std::make_pair(false,
                                      "SocketServer::listen() error calling bind at address " +
                                          _host + ":" + std::to_string(_port) + " : " +
                                          std::string(strerror(err)));
            }
        }

        //
        // Listen for connections. Specify the tcp backlog.
        //
        if (::listen(_serverFd, _backlog) < 0)
        {
            const int err {Socket::getErrno()};
            Socket::closeSocket(_serverFd);
            _serverFd = -1;
            return std::make_pair(false,
                                  "SocketServer::listen() error calling listen at address " +
                                      _host + ":" + std::to_string(_port) + " : " +
                                      std::string(strerror(err)));
        }

        if (_port == 0)
        {
            struct sockaddr_storage address;
            socklen_t length = sizeof(address);
            if (getsockname(_serverFd, reinterpret_cast<struct sockaddr*>(&address), &length) < 0)
            {
                const int err {Socket::getErrno()};
                Socket::closeSocket(_serverFd);
                _serverFd = -1;
                return std::make_pair(false,
                                      "SocketServer::listen() error calling getsockname: " +
                                          std::string(strerror(err)));
            }
            _port = ix::network_to_host_short(
                _addressFamily == AF_INET
                    ? reinterpret_cast<struct sockaddr_in*>(&address)->sin_port
                    : reinterpret_cast<struct sockaddr_in6*>(&address)->sin6_port);
        }

        return std::make_pair(true, "");
    }

    void SocketServer::start()
    {
        _stop = false;

        if (!_thread.joinable())
        {
            _thread = std::thread(&SocketServer::run, this);
        }

        if (!_gcThread.joinable())
        {
            _gcThread = std::thread(&SocketServer::runGC, this);
        }
    }

    void SocketServer::wait()
    {
        std::unique_lock<std::mutex> lock(_conditionVariableMutex);
        _conditionVariable.wait(lock);
    }

    void SocketServer::stopAcceptingConnections()
    {
        _stop = true;
    }

    void SocketServer::stop()
    {
        // Stop accepting connections, and close the 'accept' thread
        if (_thread.joinable())
        {
            _stop = true;
            // Wake up select
            if (!_acceptSelectInterrupt->notify(SelectInterrupt::kCloseRequest))
            {
                logError("SocketServer::stop: Cannot wake up from select");
            }

            _thread.join();
        }

#ifdef IXWEBSOCKET_USE_NETWORK_FRAMEWORK
        if (_networkListener)
        {
            _networkListener->stop();
            _networkListener.reset();
        }
#endif
        // Join all threads and make sure that all connections are terminated
        if (_gcThread.joinable())
        {
            _stopGc = true;
            {
                std::lock_guard<std::mutex> lock {_conditionVariableMutexGC};
                _canContinueGC = true;
            }
            _conditionVariableGC.notify_one();
            _gcThread.join();
            _stopGc = false;
        }

        _conditionVariable.notify_one();

        // stop() runs again from ~WebSocketServer() and ~SocketServer(), so
        // close the listening fd exactly once: a second close of the stale
        // number would destroy whatever descriptor another thread has since
        // opened with it.
        if (_serverFd != -1)
        {
            Socket::closeSocket(_serverFd);
            _serverFd = -1;
        }
        _stop = false;
    }

    void SocketServer::setConnectionStateFactory(
        const ConnectionStateFactory& connectionStateFactory)
    {
        _connectionStateFactory = connectionStateFactory;
    }

    //
    // join the threads for connections that have been closed
    //
    // When a connection is closed by a client, the connection state terminated
    // field becomes true, and we can use that to know that we can join that thread
    // and remove it from our _connectionsThreads data structure (a list).
    //
    void SocketServer::closeTerminatedThreads()
    {
        std::lock_guard<std::mutex> lock(_connectionsThreadsMutex);
        auto it = _connectionsThreads.begin();
        auto itEnd = _connectionsThreads.end();

        while (it != itEnd)
        {
            auto& connectionState = it->first;
            auto& thread = it->second;

            if (!connectionState->isTerminated())
            {
                ++it;
                continue;
            }

            if (thread.joinable())
            {
                thread.join();
            }
            it = _connectionsThreads.erase(it);
        }
    }

    void SocketServer::run()
    {
#ifdef IXWEBSOCKET_USE_NETWORK_FRAMEWORK
        if (_networkListener)
        {
            runNetwork();
            return;
        }
#endif
        // Set the socket to non blocking mode, so that accept calls are not blocking
        SocketConnect::configure(_serverFd);

        // Use a cryptic name to stay within the 16 bytes limit thread name limitation
        // $ echo Srv:gc:64000 | wc -c
        // 13
        setThreadName("Srv:ac:" + std::to_string(_port));

        for (;;)
        {
            if (_stop)
            {
                return;
            }

            // Use poll to check whether a new connection is in progress
            int timeoutMs = -1;
#ifdef _WIN32
            // select cannot be interrupted on Windows so we need to pass a small timeout
            timeoutMs = 10;
#endif

            bool readyToRead = true;
            PollResultType pollResult =
                Socket::poll(readyToRead, timeoutMs, _serverFd, _acceptSelectInterrupt);

            if (pollResult == PollResultType::Error)
            {
                logError("SocketServer::run() error in select: " +
                         std::string(strerror(Socket::getErrno())));
                continue;
            }

            if (pollResult != PollResultType::ReadyForRead)
            {
                continue;
            }

            // Accept a connection.
            // Use sockaddr_storage to accommodate both AF_INET and AF_INET6 addresses.
            // sockaddr_in is only 16 bytes; sockaddr_in6 is 28 bytes. On Windows, passing
            // a too-small buffer to accept() causes WSAEFAULT (error 10014).
            struct sockaddr_storage client; // client address information (IPv4 or IPv6)
            int clientFd;                   // socket connected to client
            socklen_t addressLen = sizeof(client);
            memset(&client, 0, sizeof(client));

            if ((clientFd = static_cast<int>(
                     accept(_serverFd, (struct sockaddr*) &client, &addressLen))) < 0)
            {
                if (!Socket::isWaitNeeded())
                {
                    // FIXME: that error should be propagated
                    const int err {Socket::getErrno()};
                    logError("SocketServer::run() error accepting connection: " +
                             std::to_string(err) + ", " + std::string(strerror(err)));
                }
                continue;
            }

            if (getConnectedClientsCount() >= _maxConnections ||
                getConnectionsThreadsCount() >= _maxConnections)
            {
                logError("SocketServer::run() reached max connections = " +
                         std::to_string(_maxConnections) + ". Not accepting connection");
                Socket::closeSocket(clientFd);
                continue;
            }

            if (_closeOnExec)
            {
                if (!Socket::setCloseOnExec(clientFd))
                {
                    const int err {Socket::getErrno()};
                    logError("SocketServer::run() error setting close on exec: " +
                             std::to_string(err) + ", " + std::string(strerror(err)));
                    Socket::closeSocket(clientFd);
                    continue;
                }
            }

            // Retrieve connection info, the ip address of the remote peer/client)
            std::string remoteIp;
            int remotePort;

            if (_addressFamily == AF_INET)
            {
                char remoteIp4[INET_ADDRSTRLEN];
                auto* client4 = reinterpret_cast<struct sockaddr_in*>(&client);
                if (ix::inet_ntop(AF_INET, &client4->sin_addr, remoteIp4, INET_ADDRSTRLEN) ==
                    nullptr)
                {
                    const int err {Socket::getErrno()};
                    logError("SocketServer::run() error calling inet_ntop (ipv4): " +
                             std::to_string(err) + ", " + std::string(strerror(err)));
                    Socket::closeSocket(clientFd);
                    continue;
                }

                remotePort = ix::network_to_host_short(client4->sin_port);
                remoteIp = remoteIp4;
            }
            else // AF_INET6
            {
                char remoteIp6[INET6_ADDRSTRLEN];
                auto* client6 = reinterpret_cast<struct sockaddr_in6*>(&client);
                if (ix::inet_ntop(AF_INET6, &client6->sin6_addr, remoteIp6, INET6_ADDRSTRLEN) ==
                    nullptr)
                {
                    const int err {Socket::getErrno()};
                    logError("SocketServer::run() error calling inet_ntop (ipv6): " +
                             std::to_string(err) + ", " + std::string(strerror(err)));
                    Socket::closeSocket(clientFd);
                    continue;
                }

                remotePort = ix::network_to_host_short(client6->sin6_port);
                remoteIp = remoteIp6;
            }

            // create socket
            std::string errorMsg;
            bool tls = _socketTLSOptions.tls;
            auto socket = createSocket(tls, clientFd, errorMsg, _socketTLSOptions);

            if (socket == nullptr)
            {
                logError("SocketServer::run() cannot create socket for client " + remoteIp + ":" +
                         std::to_string(remotePort) + ": " + errorMsg);
                Socket::closeSocket(clientFd);
                continue;
            }

            // Set the socket to non blocking mode + other tweaks
            SocketConnect::configure(clientFd);

            startConnection(std::move(socket), remoteIp, remotePort);
        }
    }

#ifdef IXWEBSOCKET_USE_NETWORK_FRAMEWORK
    void SocketServer::runNetwork()
    {
        setThreadName("Srv:ac:" + std::to_string(_port));
        while (!_stop)
        {
            auto result =
                Socket::poll(true, 100, _networkListener->getFd(), _acceptSelectInterrupt);
            if (result != PollResultType::ReadyForRead || _stop)
            {
                continue;
            }
            auto listenerError = _networkListener->getError();
            if (!listenerError.empty())
            {
                logError("SocketServer::run() listener failed: " + listenerError);
                return;
            }
            std::string remoteIp;
            int remotePort = 0;
            auto socket = _networkListener->take(remoteIp, remotePort);
            if (!socket)
            {
                continue;
            }
            if (getConnectedClientsCount() >= _maxConnections ||
                getConnectionsThreadsCount() >= _maxConnections)
            {
                logError("SocketServer::run() reached max connections = " +
                         std::to_string(_maxConnections));
                continue;
            }
            std::string error;
            if (!socket->init(error))
            {
                logError("SocketServer::run() tls accept failed for client " + remoteIp + ":" +
                         std::to_string(remotePort) + ": " + error);
                continue;
            }
            startConnection(std::move(socket), remoteIp, remotePort);
        }
    }
#endif

    void SocketServer::startConnection(std::unique_ptr<Socket> socket,
                                       const std::string& remoteIp,
                                       int remotePort)
    {
        if (_stop)
        {
            return;
        }
        auto connectionState = _connectionStateFactory();
        connectionState->setOnSetTerminatedCallback([this] { onSetTerminatedCallback(); });
        connectionState->setRemoteIp(remoteIp);
        connectionState->setRemotePort(remotePort);

        std::lock_guard<std::mutex> lock(_connectionsThreadsMutex);
        if (_stop)
        {
            return;
        }
        _connectionsThreads.push_back(std::make_pair(
            connectionState,
            std::thread(
                &SocketServer::acceptConnection, this, std::move(socket), connectionState)));
    }

    void SocketServer::acceptConnection(std::unique_ptr<Socket> socket,
                                        std::shared_ptr<ConnectionState> connectionState)
    {
        setThreadName("Srv:tls:" + std::to_string(_port));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        auto cancelled = [this, deadline]
        { return _stop || std::chrono::steady_clock::now() >= deadline; };
        std::string error;
        bool accepted = socket->accept(error, cancelled);
        if (!accepted || _stop)
        {
            if (!_stop)
            {
                if (cancelled())
                {
                    error = "TLS handshake timed out";
                }
                logError("SocketServer::run() tls accept failed for client " +
                         connectionState->getRemoteIp() + ":" +
                         std::to_string(connectionState->getRemotePort()) + ": " + error);
            }
            socket.reset();
            connectionState->setTerminated();
            return;
        }
        handleConnection(std::move(socket), connectionState);
    }

    size_t SocketServer::getConnectionsThreadsCount()
    {
        std::lock_guard<std::mutex> lock(_connectionsThreadsMutex);
        return _connectionsThreads.size();
    }

    void SocketServer::runGC()
    {
        // Use a cryptic name to stay within the 16 bytes limit thread name limitation
        // $ echo Srv:gc:64000 | wc -c
        // 13
        setThreadName("Srv:gc:" + std::to_string(_port));

        for (;;)
        {
            // Garbage collection to shutdown/join threads for closed connections.
            closeTerminatedThreads();

            // We quit this thread if all connections are closed and we received
            // a stop request by setting _stopGc to true.
            if (_stopGc && getConnectionsThreadsCount() == 0)
            {
                break;
            }

            // Unless we are stopping the server, wait for a connection
            // to be terminated to run the threads GC, instead of busy waiting
            // with a sleep
            if (!_stopGc)
            {
                std::unique_lock<std::mutex> lock(_conditionVariableMutexGC);
                if (!_canContinueGC)
                {
                    _conditionVariableGC.wait(lock, [this] { return _canContinueGC; });
                }
                _canContinueGC = false;
            }
        }
    }

    void SocketServer::setTLSOptions(const SocketTLSOptions& socketTLSOptions)
    {
        _socketTLSOptions = socketTLSOptions;
    }

    void SocketServer::onSetTerminatedCallback()
    {
        // a connection got terminated, we can run the connection thread GC,
        // so wake up the thread responsible for that
        {
            std::lock_guard<std::mutex> lock {_conditionVariableMutexGC};
            _canContinueGC = true;
        }
        _conditionVariableGC.notify_one();
    }

    int SocketServer::getPort()
    {
        return _port;
    }

    std::string SocketServer::getHost()
    {
        return _host;
    }

    int SocketServer::getBacklog()
    {
        return _backlog;
    }

    std::size_t SocketServer::getMaxConnections()
    {
        return _maxConnections;
    }

    int SocketServer::getAddressFamily()
    {
        return _addressFamily;
    }
} // namespace ix
