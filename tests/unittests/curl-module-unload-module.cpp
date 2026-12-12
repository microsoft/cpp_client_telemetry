//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "mat/config.h"
#include "http/HttpClient_Curl.hpp"
#include "curl-module-unload-test-api.hpp"

#include <memory>
#include <string>

namespace
{
class ResponseCallback : public MAT::IHttpResponseCallback
{
public:
    void OnHttpResponse(MAT::IHttpResponse* response) override
    {
        const int result = static_cast<int>(response->GetResult());
        delete response;

        if (g_gate != nullptr)
        {
            pthread_mutex_lock(&g_gate->mutex);
            g_gate->responseResult = result;
            g_gate->responseReceived = true;
            pthread_cond_broadcast(&g_gate->condition);
            pthread_mutex_unlock(&g_gate->mutex);
        }
    }

    static CurlModuleUnloadGate* g_gate;
};

CurlModuleUnloadGate* ResponseCallback::g_gate = nullptr;
ResponseCallback g_callback;
std::unique_ptr<MAT::HttpClient_Curl> g_client;
std::unique_ptr<MAT::IHttpRequest> g_request;

bool StartRequest(CurlModuleUnloadGate* gate, const std::string& url)
{
    if (gate == nullptr || g_client != nullptr)
    {
        return false;
    }

    ResponseCallback::g_gate = gate;
    g_client.reset(new MAT::HttpClient_Curl());
    g_request.reset(g_client->CreateRequest());
    g_request->SetUrl(url);
    g_client->SendRequestAsync(g_request.get(), &g_callback);
    return true;
}
} // namespace

extern "C" __attribute__((visibility("default"))) bool StartStalledRequest(CurlModuleUnloadGate* gate)
{
    return StartRequest(gate, "http://dns-stall.invalid/");
}

extern "C" __attribute__((visibility("default"))) bool StartSuccessfulRequest(
    CurlModuleUnloadGate* gate, const char* url)
{
    return url != nullptr && StartRequest(gate, url);
}

extern "C" __attribute__((visibility("default"))) void DestroyClient()
{
    g_client.reset();
    g_request.reset();
}

extern "C" __attribute__((visibility("default"))) bool WasResponseSuccessful()
{
    if (ResponseCallback::g_gate == nullptr)
    {
        return false;
    }
    pthread_mutex_lock(&ResponseCallback::g_gate->mutex);
    const bool success = ResponseCallback::g_gate->responseReceived &&
        ResponseCallback::g_gate->responseResult == static_cast<int>(MAT::HttpResult_OK);
    pthread_mutex_unlock(&ResponseCallback::g_gate->mutex);
    return success;
}

extern "C" __attribute__((visibility("default"))) void* GetCurlFunctionAddress()
{
    return reinterpret_cast<void*>(&curl_easy_init);
}
