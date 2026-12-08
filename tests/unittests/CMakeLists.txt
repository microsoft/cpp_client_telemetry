message(STATUS "Building unittests")

if(APPLE AND PAL_IMPLEMENTATION STREQUAL "CPP11"
    AND (MATSDK_BUILD_APPLE_HTTP OR MATSDK_PLATFORM_IOS))
  target_compile_definitions(mat PRIVATE MATSDK_APPLE_HTTP_TESTS)
endif()

set(SRCS
  AIJsonSerializerTests.cpp
  AITelemetrySystemTests.cpp
  AnnexKTests.cpp
  BackoffTests_ExponentialWithJitter.cpp
  BondSplicerTests.cpp
  bounded-input-tests.cpp
  ClockSkewManagerTests.cpp
  ContextFieldsProviderTests.cpp
  ControlPlaneProviderTests.cpp
  CorrelationVectorTests.cpp
  DebugEventSourceTests.cpp
  DeviceStateHandlerTests.cpp
  device-id-tests.cpp
  DiskLocalStorageTests.cpp
  EventFilterCollectionTests.cpp
  EventPropertiesDecoratorTests.cpp
  EventPropertiesStorageTests.cpp
  EventPropertiesTests.cpp
  GuidTests.cpp
  HttpClientCAPITests.cpp
  HttpClientCurlTests.cpp
  HttpClientManagerTests.cpp
  HttpClientTests.cpp
  HttpDeflateCompressionTests.cpp
  HttpRequestEncoderTests.cpp
  HttpResponseDecoderTests.cpp
  HttpServerTests.cpp
  InformationProviderImplTests.cpp
  KillSwitchManagerTests.cpp
  LoggerTests.cpp
  LogConfigurationTests.cpp
  LogManagerImplTests.cpp
  LogSessionDataTests.cpp
  LogSessionDataDBTests.cpp
  Main.cpp
  MemoryStorageTests.cpp
  MetaStatsTests.cpp
  MsRootCertPolicyTests.cpp
  OacrTests.cpp
  OfflineStorageTests.cpp
  OfflineStorageTests_Room.cpp
  OfflineStorageTests_SQLite.cpp
  PackagerTests.cpp
  PayloadDecoderTests.cpp
  PalTests.cpp
  RouteTests.cpp
  StringUtilsTests.cpp
  TaskDispatcherCAPITests.cpp
  TransmissionPolicyManagerTests.cpp
  TransmitProfileRuleTests.cpp
  TransmitProfilesTests.cpp
  UtilsTests.cpp
  ZlibUtilsTests.cpp
)
if(MATSDK_SQLITE_PROVIDER_RESOLVED STREQUAL "NONE")
  list(REMOVE_ITEM SRCS OfflineStorageTests_SQLite.cpp)
endif()
set(MATSDK_UNIT_TEST_DEFINITIONS)

if(NOT MSVC)
  set_source_files_properties(${SRCS}
    PROPERTIES COMPILE_FLAGS -Wno-deprecated-declarations)
endif()

# Enable Azure Monitor unit tests when the module is present.
# The AIJsonSerializer test sources are guarded by HAVE_MAT_AI.
if (EXISTS "${PROJECT_SOURCE_DIR}/lib/modules/azmon/AIJsonSerializer.hpp")
  list(APPEND MATSDK_UNIT_TEST_DEFINITIONS HAVE_MAT_AI)
  if(MATSDK_BUILD_AZMON AND EXISTS
      "${PROJECT_SOURCE_DIR}/lib/modules/azmon/tests/AIHttpPartialResponseHandlerTests.cpp")
    list(APPEND SRCS
      "${PROJECT_SOURCE_DIR}/lib/modules/azmon/tests/AIHttpPartialResponseHandlerTests.cpp")
  endif()
endif()

if (APPLE)
  if (MATSDK_PLATFORM_IOS)
    list(APPEND SRCS SysInfoUtilsTests_iOS.cpp)
  else()
    list(APPEND SRCS SysInfoUtilsTests_Mac.cpp)
  endif()
endif()

if (WIN32)
  list(APPEND SRCS NetworkDetectorTests.cpp)
endif()

if (EXISTS "${PROJECT_SOURCE_DIR}/lib/modules/exp/tests")
    list(APPEND SRCS
        "${PROJECT_SOURCE_DIR}/lib/modules/exp/tests/unittests/ECSConfigCacheTests.cpp"
        "${PROJECT_SOURCE_DIR}/lib/modules/exp/tests/unittests/ECSClientUtilsTests.cpp"
        "${PROJECT_SOURCE_DIR}/lib/modules/exp/tests/unittests/ECSClientTests.cpp"
        )
endif()
        
if(EXISTS "${PROJECT_SOURCE_DIR}/lib/modules/privacyguard/" AND MATSDK_BUILD_PRIVACYGUARD)
  list(APPEND MATSDK_UNIT_TEST_DEFINITIONS HAVE_MAT_PRIVACYGUARD)
  list(APPEND SRCS
  "${PROJECT_SOURCE_DIR}/lib/modules/privacyguard/tests/unittests/InitializationConfigurationTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/privacyguard/tests/unittests/PrivacyConcernEventTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/privacyguard/tests/unittests/PrivacyConcernMetadataProviderTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/privacyguard/tests/unittests/PrivacyGuardTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/privacyguard/tests/unittests/SystematicSamplerTests.cpp"
  )
endif()

if(EXISTS "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/" AND MATSDK_BUILD_SANITIZER)
  list(APPEND SRCS
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SanitizerJwtTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SanitizerProviderTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SanitizerSitePathTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SanitizerStringUtilsTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SanitizerUrlTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SanitizerTrieTests.cpp"
  "${PROJECT_SOURCE_DIR}/lib/modules/sanitizer/tests/unittests/SPOPasswordTests.cpp"
  )
endif()

if(EXISTS "${PROJECT_SOURCE_DIR}/lib/modules/dataviewer/")
  list(APPEND SRCS
     "${PROJECT_SOURCE_DIR}/lib/modules/dataviewer/tests/unittests/DefaultDataViewerTests.cpp"
     DataViewerCollectionTests.cpp
  )
endif()

source_group(" "      REGULAR_EXPRESSION "")
source_group("common" REGULAR_EXPRESSION "/tests/common/")

if(MATSDK_PLATFORM_IOS)
  add_library(UnitTests STATIC ${SRCS} ${TESTS_COMMON_SRCS})
else()
  add_executable(UnitTests ${SRCS} ${TESTS_COMMON_SRCS})
endif()
target_link_libraries(UnitTests PRIVATE matsdk_test_config)
if(MATSDK_UNIT_TEST_DEFINITIONS)
  target_compile_definitions(UnitTests PRIVATE ${MATSDK_UNIT_TEST_DEFINITIONS})
endif()

target_link_libraries(UnitTests PRIVATE
  mat
  ZLIB::ZLIB
  gtest
  gmock)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # HttpClientCurlTests interposes getaddrinfo() and forwards via dlsym().
  target_link_libraries(UnitTests PRIVATE ${CMAKE_DL_LIBS})
endif()
if(TARGET matsdk_curl_dependency)
  # HttpClientCurlTests includes curl headers; mat links curl privately.
  target_link_libraries(UnitTests PRIVATE matsdk_curl_dependency)
endif()
if(NOT MATSDK_SQLITE_PROVIDER_RESOLVED STREQUAL "NONE")
  target_link_libraries(UnitTests PRIVATE SQLite3::SQLite3)
endif()
if(TARGET nlohmann_json::nlohmann_json)
  target_link_libraries(UnitTests PRIVATE nlohmann_json::nlohmann_json)
endif()

add_test(NAME UnitTests COMMAND UnitTests
  "--gtest_output=xml:${PROJECT_BINARY_DIR}/test-reports/UnitTests.xml")
set_tests_properties(UnitTests PROPERTIES WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND MATSDK_CURL_PROVIDER_UPPER STREQUAL "FETCH")
  find_package(Threads REQUIRED)

  add_library(CurlModuleUnloadModule MODULE
    curl-module-unload-module.cpp
  )
  target_include_directories(CurlModuleUnloadModule PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  # The module includes HttpClient_Curl.hpp, so it needs the fetched curl headers.
  target_link_libraries(CurlModuleUnloadModule PRIVATE matsdk_test_config mat matsdk_curl_dependency)
  set_target_properties(CurlModuleUnloadModule PROPERTIES PREFIX "")

  add_executable(CurlModuleUnloadTest
    curl-module-unload-test.cpp
  )
  target_include_directories(CurlModuleUnloadTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(CurlModuleUnloadTest PRIVATE matsdk_test_config Threads::Threads ${CMAKE_DL_LIBS})
  set_target_properties(CurlModuleUnloadTest PROPERTIES ENABLE_EXPORTS ON)

  add_dependencies(UnitTests CurlModuleUnloadModule CurlModuleUnloadTest)
  add_test(NAME CurlModuleUnloadStalledDns
    COMMAND CurlModuleUnloadTest $<TARGET_FILE:CurlModuleUnloadModule> stalled-dns)
  add_test(NAME CurlModuleUnloadAfterSuccessfulTransfer
    COMMAND CurlModuleUnloadTest $<TARGET_FILE:CurlModuleUnloadModule> successful-transfer)
  set_tests_properties(CurlModuleUnloadStalledDns CurlModuleUnloadAfterSuccessfulTransfer
    PROPERTIES TIMEOUT 20)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND MATSDK_CURL_PROVIDER_UPPER STREQUAL "SYSTEM"
    AND CURL_LIBRARY_RELEASE MATCHES "\\.so")
  execute_process(
    COMMAND "${CMAKE_NM}" -D --with-symbol-versions "${CURL_LIBRARY_RELEASE}"
    RESULT_VARIABLE curlNmResult
    OUTPUT_VARIABLE curlDynamicSymbols
    ERROR_QUIET
  )
  if(curlNmResult EQUAL 0)
    string(REGEX MATCH "curl_easy_init@+([^ \t\r\n]+)" curlVersionedSymbol "${curlDynamicSymbols}")
    set(curlSymbolVersion "${CMAKE_MATCH_1}")
  endif()

  if(curlSymbolVersion)
    set(curlShimVersionScript "${CMAKE_CURRENT_BINARY_DIR}/curl-runtime-shim.map")
    file(WRITE "${curlShimVersionScript}"
      "${curlSymbolVersion} {\n  global: curl_*;\n  local: *;\n};\n")

    add_library(CurlOptionalSymbolLoadModule MODULE
      curl-optional-symbol-load-module.cpp
    )
    target_include_directories(CurlOptionalSymbolLoadModule PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(CurlOptionalSymbolLoadModule PRIVATE matsdk_test_config mat)
    set_target_properties(CurlOptionalSymbolLoadModule PROPERTIES PREFIX "")

    add_executable(CurlOptionalSymbolLoadTest
      curl-optional-symbol-load-test.cpp
    )
    target_link_libraries(CurlOptionalSymbolLoadTest PRIVATE "${CMAKE_DL_LIBS}")

    foreach(shim IN ITEMS CurlRuntimeShimMultiWait CurlRuntimeShimNoWait)
      string(TOLOWER "${shim}" shimDirectoryName)
      set(shimDirectory "${CMAKE_CURRENT_BINARY_DIR}/${shimDirectoryName}")
      add_library(${shim} SHARED curl-runtime-shim.cpp)
      target_link_options(${shim} PRIVATE "LINKER:--version-script=${curlShimVersionScript}")
      set_target_properties(${shim} PROPERTIES
        OUTPUT_NAME curl
        SOVERSION 4
        LIBRARY_OUTPUT_DIRECTORY "${shimDirectory}"
      )
    endforeach()
    target_compile_definitions(CurlRuntimeShimMultiWait PRIVATE CURL_RUNTIME_SHIM_WITH_MULTI_WAIT)

    add_dependencies(UnitTests
      CurlOptionalSymbolLoadModule
      CurlOptionalSymbolLoadTest
      CurlRuntimeShimMultiWait
      CurlRuntimeShimNoWait
    )
    add_test(NAME CurlOptionalSymbolLoadWithoutPoll
      COMMAND CurlOptionalSymbolLoadTest
        $<TARGET_FILE:CurlOptionalSymbolLoadModule>
        $<TARGET_FILE:CurlRuntimeShimMultiWait>
        no-poll
    )
    add_test(NAME CurlOptionalSymbolLoadWithoutPollOrWait
      COMMAND CurlOptionalSymbolLoadTest
        $<TARGET_FILE:CurlOptionalSymbolLoadModule>
        $<TARGET_FILE:CurlRuntimeShimNoWait>
        no-wait
    )
    set_tests_properties(CurlOptionalSymbolLoadWithoutPoll
      PROPERTIES ENVIRONMENT "LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/curlruntimeshimmultiwait")
    set_tests_properties(CurlOptionalSymbolLoadWithoutPollOrWait
      PROPERTIES ENVIRONMENT "LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/curlruntimeshimnowait")
  else()
    message(STATUS "Skipping optional-symbol load tests: unable to read the libcurl symbol version")
  endif()
endif()
