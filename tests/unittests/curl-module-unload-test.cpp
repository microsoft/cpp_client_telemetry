//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "curl-module-unload-test-api.hpp"

#include <dlfcn.h>
#include <netdb.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace
{
CurlModuleUnloadGate* g_gate = nullptr;

using StartStalledRequestFn = bool (*)(CurlModuleUnloadGate*);
using StartSuccessfulRequestFn = bool (*)(CurlModuleUnloadGate*, const char*);
using DestroyClientFn = void (*)();
using WasResponseSuccessfulFn = bool (*)();
using GetCurlFunctionAddressFn = void* (*)();

enum class GateFlag
{
    ResolverEntered,
    ResolverReturned,
    ResponseReceived
};

bool IsSet(const CurlModuleUnloadGate& gate, GateFlag flag)
{
    switch (flag)
    {
    case GateFlag::ResolverEntered:
        return gate.resolverEntered;
    case GateFlag::ResolverReturned:
        return gate.resolverReturned;
    case GateFlag::ResponseReceived:
        return gate.responseReceived;
    }
    return false;
}

bool WaitForFlag(CurlModuleUnloadGate& gate, GateFlag flag, int timeoutSeconds)
{
    timespec deadline {};
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0)
    {
        return false;
    }
    deadline.tv_sec += timeoutSeconds;

    pthread_mutex_lock(&gate.mutex);
    int result = 0;
    while (!IsSet(gate, flag) && result == 0)
    {
        result = pthread_cond_timedwait(&gate.condition, &gate.mutex, &deadline);
    }
    const bool ready = IsSet(gate, flag);
    pthread_mutex_unlock(&gate.mutex);
    return ready;
}

class LocalHttpServer
{
public:
    bool Start()
    {
        m_socket = socket(AF_INET, SOCK_STREAM, 0);
        if (m_socket < 0)
        {
            return false;
        }

        int reuseAddress = 1;
        setsockopt(m_socket, SOL_SOCKET, SO_REUSEADDR, &reuseAddress, sizeof(reuseAddress));
        sockaddr_in address {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(m_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(m_socket, 1) != 0)
        {
            close(m_socket);
            m_socket = -1;
            return false;
        }

        socklen_t addressSize = sizeof(address);
        if (getsockname(m_socket, reinterpret_cast<sockaddr*>(&address), &addressSize) != 0)
        {
            close(m_socket);
            m_socket = -1;
            return false;
        }
        m_port = ntohs(address.sin_port);
        m_worker = std::thread([this]() { ServeOneRequest(); });
        return true;
    }

    ~LocalHttpServer()
    {
        if (m_socket >= 0)
        {
            shutdown(m_socket, SHUT_RDWR);
            close(m_socket);
        }
        if (m_worker.joinable())
        {
            m_worker.join();
        }
    }

    std::string Url(const char* hostname) const
    {
        return "http://" + std::string(hostname) + ":" + std::to_string(m_port) + "/";
    }

private:
    void ServeOneRequest()
    {
        const int client = accept(m_socket, nullptr, nullptr);
        if (client < 0)
        {
            return;
        }

        char request[2048];
        recv(client, request, sizeof(request), 0);
        static const char response[] =
            "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send(client, response, sizeof(response) - 1, MSG_NOSIGNAL);
        close(client);
    }

    int m_socket {-1};
    uint16_t m_port {0};
    std::thread m_worker;
};

template <typename T>
T LoadFunction(void* module, const char* name)
{
    dlerror();
    void* symbol = dlsym(module, name);
    if (dlerror() != nullptr)
    {
        return nullptr;
    }
    return reinterpret_cast<T>(symbol);
}
} // namespace

extern "C" int getaddrinfo(
    const char* node, const char* service, const addrinfo* hints, addrinfo** result)
{
    using GetAddrInfoFn = int (*)(const char*, const char*, const addrinfo*, addrinfo**);
    static GetAddrInfoFn realGetAddrInfo =
        reinterpret_cast<GetAddrInfoFn>(dlsym(RTLD_NEXT, "getaddrinfo"));
    if (realGetAddrInfo == nullptr)
    {
        return EAI_FAIL;
    }

    if (g_gate != nullptr && node != nullptr && std::strcmp(node, "dns-stall.invalid") == 0)
    {
        pthread_mutex_lock(&g_gate->mutex);
        g_gate->resolverEntered = true;
        pthread_cond_broadcast(&g_gate->condition);
        while (!g_gate->resolverReleased)
        {
            pthread_cond_wait(&g_gate->condition, &g_gate->mutex);
        }
        g_gate->resolverReturned = true;
        pthread_cond_broadcast(&g_gate->condition);
        pthread_mutex_unlock(&g_gate->mutex);
        return EAI_AGAIN;
    }

    if (g_gate != nullptr && node != nullptr && std::strcmp(node, "idle-worker.invalid") == 0)
    {
        const int status = realGetAddrInfo("127.0.0.1", service, hints, result);
        pthread_mutex_lock(&g_gate->mutex);
        g_gate->resolverReturned = true;
        pthread_cond_broadcast(&g_gate->condition);
        pthread_mutex_unlock(&g_gate->mutex);
        return status;
    }
    return realGetAddrInfo(node, service, hints, result);
}

int main(int argc, char** argv)
{
    if (argc != 3 || (std::strcmp(argv[2], "stalled-dns") != 0 &&
                      std::strcmp(argv[2], "successful-transfer") != 0))
    {
        std::fprintf(stderr, "usage: %s <module> <stalled-dns|successful-transfer>\n", argv[0]);
        return 2;
    }

    unsetenv("http_proxy");
    unsetenv("https_proxy");
    unsetenv("all_proxy");
    unsetenv("HTTP_PROXY");
    unsetenv("HTTPS_PROXY");
    unsetenv("ALL_PROXY");

    CurlModuleUnloadGate gate {};
    pthread_mutex_init(&gate.mutex, nullptr);
    pthread_cond_init(&gate.condition, nullptr);
    g_gate = &gate;

    LocalHttpServer server;
    const bool stalledDns = std::strcmp(argv[2], "stalled-dns") == 0;
    if (!stalledDns && !server.Start())
    {
        std::fprintf(stderr, "failed to start localhost HTTP server\n");
        return 1;
    }

    void* module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (module == nullptr)
    {
        std::fprintf(stderr, "dlopen failed: %s\n", dlerror());
        return 1;
    }

    const auto startStalled = LoadFunction<StartStalledRequestFn>(module, "StartStalledRequest");
    const auto startSuccessful = LoadFunction<StartSuccessfulRequestFn>(module, "StartSuccessfulRequest");
    const auto destroyClient = LoadFunction<DestroyClientFn>(module, "DestroyClient");
    const auto responseSucceeded = LoadFunction<WasResponseSuccessfulFn>(module, "WasResponseSuccessful");
    const auto getCurlFunctionAddress =
        LoadFunction<GetCurlFunctionAddressFn>(module, "GetCurlFunctionAddress");
    if (startStalled == nullptr || startSuccessful == nullptr || destroyClient == nullptr ||
        responseSucceeded == nullptr || getCurlFunctionAddress == nullptr)
    {
        std::fprintf(stderr, "failed to load module test functions\n");
        dlclose(module);
        return 1;
    }

    void* curlFunctionAddress = getCurlFunctionAddress();
    const bool started = stalledDns
        ? startStalled(&gate)
        : startSuccessful(&gate, server.Url("idle-worker.invalid").c_str());
    if (!started)
    {
        std::fprintf(stderr, "failed to start HTTP request\n");
        dlclose(module);
        return 1;
    }

    if (!WaitForFlag(gate, stalledDns ? GateFlag::ResolverEntered : GateFlag::ResponseReceived, 10))
    {
        std::fprintf(stderr, "request did not reach the expected resolver/response state\n");
        destroyClient();
        dlclose(module);
        return 1;
    }
    if (!stalledDns && !responseSucceeded())
    {
        std::fprintf(stderr, "DNS-interposed request failed\n");
        destroyClient();
        dlclose(module);
        return 1;
    }
    if (!stalledDns && !WaitForFlag(gate, GateFlag::ResolverReturned, 5))
    {
        std::fprintf(stderr, "successful request did not use the test resolver\n");
        destroyClient();
        dlclose(module);
        return 1;
    }

    const auto destroyStart = std::chrono::steady_clock::now();
    destroyClient();
    const auto destroyTime = std::chrono::steady_clock::now() - destroyStart;
    if (destroyTime > std::chrono::seconds(3))
    {
        std::fprintf(stderr, "client destruction blocked while resolver worker was active\n");
        dlclose(module);
        return 1;
    }
    if (stalledDns && !WaitForFlag(gate, GateFlag::ResponseReceived, 5))
    {
        std::fprintf(stderr, "stalled request callback did not complete during destruction\n");
        dlclose(module);
        return 1;
    }

    if (dlclose(module) != 0)
    {
        std::fprintf(stderr, "dlclose failed: %s\n", dlerror());
        return 1;
    }

    Dl_info curlInfo {};
    if (dladdr(curlFunctionAddress, &curlInfo) == 0 || curlInfo.dli_fbase == nullptr)
    {
        std::fprintf(stderr, "libcurl-containing module was unloaded after dlclose\n");
        return 1;
    }

    if (stalledDns)
    {
        pthread_mutex_lock(&gate.mutex);
        gate.resolverReleased = true;
        pthread_cond_broadcast(&gate.condition);
        pthread_mutex_unlock(&gate.mutex);
        if (!WaitForFlag(gate, GateFlag::ResolverReturned, 5))
        {
            std::fprintf(stderr, "stalled resolver did not return after release\n");
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (dladdr(curlFunctionAddress, &curlInfo) == 0)
        {
            std::fprintf(stderr, "libcurl-containing module unloaded while resolver returned\n");
            return 1;
        }
    }

    std::printf("%s unload regression passed\n", argv[2]);
    return 0;
}
