//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "mat/config.h"
#include "http/HttpClient_Curl.hpp"

extern "C" __attribute__((visibility("default"))) MAT::HttpClient_Curl* CreateCurlHttpClient()
{
    return new MAT::HttpClient_Curl();
}

extern "C" __attribute__((visibility("default"))) void DestroyCurlHttpClient(
    MAT::HttpClient_Curl* client)
{
    delete client;
}
