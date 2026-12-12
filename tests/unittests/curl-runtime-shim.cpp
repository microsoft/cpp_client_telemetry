//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
// These inert stubs only satisfy loader relocations; the test never calls them.
extern "C"
{
#define DECLARE_CURL_STUB(name) void name();
DECLARE_CURL_STUB(curl_easy_cleanup)
DECLARE_CURL_STUB(curl_easy_getinfo)
DECLARE_CURL_STUB(curl_easy_init)
DECLARE_CURL_STUB(curl_easy_perform)
DECLARE_CURL_STUB(curl_easy_setopt)
DECLARE_CURL_STUB(curl_easy_strerror)
DECLARE_CURL_STUB(curl_global_init)
DECLARE_CURL_STUB(curl_multi_add_handle)
DECLARE_CURL_STUB(curl_multi_cleanup)
DECLARE_CURL_STUB(curl_multi_info_read)
DECLARE_CURL_STUB(curl_multi_init)
DECLARE_CURL_STUB(curl_multi_perform)
DECLARE_CURL_STUB(curl_multi_remove_handle)
DECLARE_CURL_STUB(curl_multi_setopt)
DECLARE_CURL_STUB(curl_multi_strerror)
DECLARE_CURL_STUB(curl_slist_append)
DECLARE_CURL_STUB(curl_slist_free_all)
DECLARE_CURL_STUB(curl_version_info)
#if defined(CURL_RUNTIME_SHIM_WITH_MULTI_WAIT)
DECLARE_CURL_STUB(curl_multi_wait)
#endif
#undef DECLARE_CURL_STUB

#define DEFINE_CURL_STUB(name) void name() {}
DEFINE_CURL_STUB(curl_easy_cleanup)
DEFINE_CURL_STUB(curl_easy_getinfo)
DEFINE_CURL_STUB(curl_easy_init)
DEFINE_CURL_STUB(curl_easy_perform)
DEFINE_CURL_STUB(curl_easy_setopt)
DEFINE_CURL_STUB(curl_easy_strerror)
DEFINE_CURL_STUB(curl_global_init)
DEFINE_CURL_STUB(curl_multi_add_handle)
DEFINE_CURL_STUB(curl_multi_cleanup)
DEFINE_CURL_STUB(curl_multi_info_read)
DEFINE_CURL_STUB(curl_multi_init)
DEFINE_CURL_STUB(curl_multi_perform)
DEFINE_CURL_STUB(curl_multi_remove_handle)
DEFINE_CURL_STUB(curl_multi_setopt)
DEFINE_CURL_STUB(curl_multi_strerror)
DEFINE_CURL_STUB(curl_slist_append)
DEFINE_CURL_STUB(curl_slist_free_all)
DEFINE_CURL_STUB(curl_version_info)
#if defined(CURL_RUNTIME_SHIM_WITH_MULTI_WAIT)
DEFINE_CURL_STUB(curl_multi_wait)
#endif
#undef DEFINE_CURL_STUB
}
