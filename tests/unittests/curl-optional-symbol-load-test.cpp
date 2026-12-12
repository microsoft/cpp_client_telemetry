//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include <dlfcn.h>
#include <link.h>
#include <limits.h>
#include <stdlib.h>

#include <cstdio>
#include <cstring>

namespace
{
bool IsExpectedRuntimeLoaded(void* module, const char* expectedPath)
{
    char expected[PATH_MAX];
    if (realpath(expectedPath, expected) == nullptr)
    {
        return false;
    }

    link_map* moduleMap = nullptr;
    if (dlinfo(module, RTLD_DI_LINKMAP, &moduleMap) != 0 || moduleMap == nullptr)
    {
        return false;
    }

    for (link_map* current = moduleMap; current != nullptr; current = current->l_next)
    {
        if (current->l_name == nullptr || std::strstr(current->l_name, "libcurl.so") == nullptr)
        {
            continue;
        }

        char actual[PATH_MAX];
        if (realpath(current->l_name, actual) != nullptr && std::strcmp(expected, actual) == 0)
        {
            return true;
        }
    }
    return false;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 4 || (std::strcmp(argv[3], "no-poll") != 0 && std::strcmp(argv[3], "no-wait") != 0))
    {
        std::fprintf(stderr, "usage: %s <module> <runtime-shim> <no-poll|no-wait>\n", argv[0]);
        return 2;
    }

    void* module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (module == nullptr)
    {
        std::fprintf(stderr, "SDK module failed to load: %s\n", dlerror());
        return 1;
    }

    void* runtime = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (runtime == nullptr)
    {
        std::fprintf(stderr, "runtime shim failed to load: %s\n", dlerror());
        dlclose(module);
        return 1;
    }

    if (!IsExpectedRuntimeLoaded(module, argv[2]))
    {
        std::fprintf(stderr, "SDK module did not load the expected curl runtime shim\n");
        dlclose(runtime);
        dlclose(module);
        return 1;
    }

    const bool hasPoll = dlsym(runtime, "curl_multi_poll") != nullptr;
    const bool hasWait = dlsym(runtime, "curl_multi_wait") != nullptr;
    const bool expectedWait = std::strcmp(argv[3], "no-poll") == 0;
    if (hasPoll || (hasWait != expectedWait))
    {
        std::fprintf(stderr, "runtime shim exposes unexpected curl_multi_poll/curl_multi_wait symbols\n");
        dlclose(runtime);
        dlclose(module);
        return 1;
    }

    std::printf("SDK module loaded with expected optional curl symbols absent\n");
    dlclose(runtime);
    dlclose(module);
    return 0;
}
