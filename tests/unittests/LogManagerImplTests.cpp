//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "api/LogManagerImpl.hpp"
#include "common/Common.hpp"
#include "common/MockIOfflineStorage.hpp"
#include "LogManagerProvider.hpp"
#include <future>
#include <stdexcept>

using namespace testing;
using namespace MAT;

class TestLogManagerImpl : public LogManagerImpl
{
   public:
    TestLogManagerImpl(ILogConfiguration& configuration) :
        TestLogManagerImpl(configuration, false)
    {
    }
    TestLogManagerImpl(ILogConfiguration& configuration, bool deferSystemStart) :
        LogManagerImpl(configuration, deferSystemStart)
    {
    }

    using LogManagerImpl::m_httpClient;
    // using LogManagerImpl::m_ownHttpClient;
    using LogManagerImpl::InitializeModules;
    using LogManagerImpl::m_modules;
    using LogManagerImpl::TeardownModules;
};

class TestHttpClient : public IHttpClient
{
   public:
    IHttpRequest* theOnlyRequest = nullptr;
    virtual IHttpRequest* CreateRequest() override
    {
        return theOnlyRequest;
    }
    virtual void SendRequestAsync(IHttpRequest*, IHttpResponseCallback*) override
    {
    }
    virtual void CancelRequestAsync(std::string const&) override
    {
    }
};

TEST(LogManagerImplTests, Constructor_HttpClientIsNullptr_ConstructsOwnHttpClient)
{
    ILogConfiguration configuration;
#ifdef HAVE_MAT_DEFAULT_HTTP_CLIENT
    TestLogManagerImpl logManager{configuration};
    ASSERT_NE(logManager.m_httpClient, nullptr);
#else
    EXPECT_THROW(TestLogManagerImpl{configuration}, std::invalid_argument);
#endif
}

TEST(LogManagerImplTests, Constructor_HttpClientIsNotNullptr_HttpClientIsSet)
{
    ILogConfiguration configuration;
    // TestLogManagerImpl logManager { configuration, &httpClient, true };
    // ASSERT_EQ(logManager.m_httpClient, &httpClient);
    auto httpClient = std::make_shared<TestHttpClient>();
    configuration.AddModule(CFG_MODULE_HTTP_CLIENT, httpClient);
    TestLogManagerImpl logManager{configuration, true};
    ASSERT_EQ(logManager.m_httpClient, httpClient);
}

TEST(LogManagerImplTests, DeadLoggersAreDead)
{
    ILogConfiguration configuration;
    auto httpClient = std::make_shared<TestHttpClient>();
    httpClient->theOnlyRequest = new SimpleHttpRequest("fred");
    configuration.AddModule(CFG_MODULE_HTTP_CLIENT, httpClient);
    size_t onEntry = LogManagerImpl::GetDeadLoggerCount();
    TestLogManagerImpl logManager{configuration};
    logManager.PauseTransmission();
    ASSERT_EQ(onEntry, LogManagerImpl::GetDeadLoggerCount());
    auto logger = logManager.GetLogger("fred");
    logManager.FlushAndTeardown();
    ASSERT_EQ(onEntry + 1, LogManagerImpl::GetDeadLoggerCount());
    logger->LogEvent("DeadLoggerEvent");
}

#ifdef HAVE_MAT_STORAGE
TEST(LogManagerImplTests, FailedPerRecordShutdownCanBeRetriedBeforeRelease)
{
    ILogConfiguration configuration;
    configuration[CFG_STR_FACTORY_NAME] = "storage-shutdown-retry";
    configuration[CFG_INT_MAX_TEARDOWN_TIME] = 0;
    configuration[CFG_INT_RAM_QUEUE_SIZE] = 1024 * 1024;
    configuration.AddModule(CFG_MODULE_HTTP_CLIENT, std::make_shared<TestHttpClient>());
    auto disk = std::make_shared<NiceMock<MockIOfflineStorage>>();
    configuration.AddModule(CFG_MODULE_OFFLINE_STORAGE, disk);

    status_t status;
    auto manager = LogManagerProvider::CreateLogManager(configuration, status);
    ASSERT_EQ(status, STATUS_SUCCESS);
    ASSERT_NE(manager, nullptr);
    ASSERT_EQ(manager->PauseTransmission(), STATUS_SUCCESS);
    auto logger = manager->GetLogger("test-tenant");
    ASSERT_NE(logger, nullptr);
    logger->LogEvent("StorageShutdownRetry");

    std::string failedRecord;
    EXPECT_CALL(*disk, StoreRecord(_)).WillOnce(Invoke([&](StorageRecord const& record) {
        failedRecord = record.id;
        return false;
    }));
    EXPECT_CALL(*disk, Shutdown()).Times(0);
    // The void API reports nothing; the record stays queued for Release() to retry.
    manager->FlushAndTeardown();
    ASSERT_FALSE(failedRecord.empty());
    ASSERT_TRUE(Mock::VerifyAndClearExpectations(disk.get()));

    EXPECT_CALL(*disk, StoreRecord(Field(&StorageRecord::id, failedRecord)))
        .WillOnce(Return(true));
    EXPECT_CALL(*disk, Shutdown());
    EXPECT_EQ(LogManagerProvider::Release(configuration), STATUS_SUCCESS);
}

TEST(LogManagerImplTests, ConcurrentFlushAndTeardownWaitsForTheFirstCaller)
{
    ILogConfiguration configuration;
    configuration[CFG_STR_FACTORY_NAME] = "concurrent-teardown";
    configuration[CFG_INT_MAX_TEARDOWN_TIME] = 0;
    configuration[CFG_INT_RAM_QUEUE_SIZE] = 1024 * 1024;
    configuration.AddModule(CFG_MODULE_HTTP_CLIENT, std::make_shared<TestHttpClient>());
    auto disk = std::make_shared<NiceMock<MockIOfflineStorage>>();
    configuration.AddModule(CFG_MODULE_OFFLINE_STORAGE, disk);

    status_t status;
    auto manager = LogManagerProvider::CreateLogManager(configuration, status);
    ASSERT_EQ(status, STATUS_SUCCESS);
    ASSERT_NE(manager, nullptr);
    ASSERT_EQ(manager->PauseTransmission(), STATUS_SUCCESS);
    auto logger = manager->GetLogger("test-tenant");
    ASSERT_NE(logger, nullptr);
    logger->LogEvent("ConcurrentTeardown");

    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    EXPECT_CALL(*disk, StoreRecord(_)).WillOnce(Invoke([&](StorageRecord const&) {
        entered.set_value();
        released.wait();
        return true;
    }));
    auto impl = static_cast<LogManagerImpl*>(manager);
    auto first = std::async(std::launch::async, [impl] { return impl->FlushAndTeardownWithStatus(); });
    entered.get_future().wait();
    auto second = std::async(std::launch::async, [impl] { return impl->FlushAndTeardownWithStatus(); });
    EXPECT_EQ(second.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    release.set_value();
    EXPECT_TRUE(first.get());
    EXPECT_TRUE(second.get());
    EXPECT_EQ(LogManagerProvider::Release(configuration), STATUS_SUCCESS);
}
enum class ReleaseRoute { Exclusive, SharedByConfig, SharedByName };

class LogManagerFinalReleaseTests : public TestWithParam<ReleaseRoute>
{
};

TEST_P(LogManagerFinalReleaseTests, FailedFinalFlushPreservesLeaseAndRetriesTheRecord)
{
    const auto route = GetParam();
    const bool shared = route != ReleaseRoute::Exclusive;
    const std::string name = "final-release-" + std::to_string(static_cast<int>(route));
    ILogConfiguration configuration;
    configuration[CFG_STR_FACTORY_NAME] = name.c_str();
    if (shared)
    {
        configuration[CFG_MAP_FACTORY_CONFIG][CFG_STR_FACTORY_HOST] = name.c_str();
    }
    configuration[CFG_INT_MAX_TEARDOWN_TIME] = 0;
    configuration[CFG_INT_RAM_QUEUE_SIZE] = 1024 * 1024;
    configuration.AddModule(CFG_MODULE_HTTP_CLIENT, std::make_shared<TestHttpClient>());
    auto disk = std::make_shared<NiceMock<MockIOfflineStorage>>();
    configuration.AddModule(CFG_MODULE_OFFLINE_STORAGE, disk);

    status_t status;
    auto manager = LogManagerProvider::CreateLogManager(configuration, status);
    ASSERT_EQ(status, STATUS_SUCCESS);
    ASSERT_NE(manager, nullptr);
    ASSERT_EQ(manager->PauseTransmission(), STATUS_SUCCESS);
    auto logger = manager->GetLogger("test-tenant");
    ASSERT_NE(logger, nullptr);
    logger->LogEvent("FinalReleaseRetry");

    ILogConfiguration guest;
    guest[CFG_STR_FACTORY_NAME] = "final-release-guest";
    guest[CFG_MAP_FACTORY_CONFIG][CFG_STR_FACTORY_HOST] = name.c_str();
    EXPECT_CALL(*disk, Shutdown()).Times(0);
    if (shared)
    {
        EXPECT_CALL(*disk, StoreRecord(_)).Times(0);
        ASSERT_EQ(LogManagerProvider::CreateLogManager(guest, status), manager);
        ASSERT_EQ(LogManagerProvider::Release(guest), STATUS_SUCCESS);
        ASSERT_TRUE(Mock::VerifyAndClearExpectations(disk.get()));
        EXPECT_CALL(*disk, Shutdown()).Times(0);
    }

    const auto release = [&] {
        return route == ReleaseRoute::SharedByName ? LogManagerProvider::Release(name.c_str())
                                                   : LogManagerProvider::Release(configuration);
    };
    std::string failedRecord;
    EXPECT_CALL(*disk, StoreRecord(_)).WillOnce(Invoke([&](const StorageRecord& record) {
        failedRecord = record.id;
        EXPECT_EQ(release(), STATUS_EFAIL);
        EXPECT_EQ(LogManagerProvider::CreateLogManager(shared ? guest : configuration, status), nullptr);
        EXPECT_EQ(status, STATUS_EFAIL);
        return false;
    }));
    ASSERT_EQ(release(), STATUS_EFAIL);
    ASSERT_FALSE(failedRecord.empty());
    EXPECT_EQ(LogManagerProvider::CreateLogManager(shared ? guest : configuration, status), nullptr);
    EXPECT_EQ(status, STATUS_EFAIL);
    ASSERT_TRUE(Mock::VerifyAndClearExpectations(disk.get()));

    EXPECT_CALL(*disk, StoreRecord(Field(&StorageRecord::id, failedRecord))).WillOnce(Return(true));
    EXPECT_CALL(*disk, Shutdown());
    EXPECT_EQ(release(), STATUS_SUCCESS);
    EXPECT_EQ(release(), STATUS_EFAIL);
}

INSTANTIATE_TEST_SUITE_P(FactoryRoutes, LogManagerFinalReleaseTests,
    Values(ReleaseRoute::Exclusive, ReleaseRoute::SharedByConfig, ReleaseRoute::SharedByName));
#endif

TEST(LogManagerImplTests, InMemoryCachePathIsNotMovedUnderTempDirectory)
{
    ILogConfiguration configuration;
    configuration[CFG_STR_CACHE_FILE_PATH] = ":memory:";
    configuration.AddModule(CFG_MODULE_HTTP_CLIENT, std::make_shared<TestHttpClient>());
    TestLogManagerImpl logManager{configuration, true};
    EXPECT_STREQ(":memory:", static_cast<const char*>(logManager.GetLogConfiguration()[CFG_STR_CACHE_FILE_PATH]));
}
TEST(LogManagerImplTests, NotPausedInitially)
{
    ILogConfiguration configuration;
    TestLogManagerImpl logManager{configuration};
    ASSERT_TRUE(logManager.StartActivity());
    logManager.EndActivity();
}

TEST(LogManagerImplTests, ImmediateNotify)
{
    ILogConfiguration configuration;
    TestLogManagerImpl logManager{configuration};
    auto waiter = std::async([&logManager]() -> void {
        logManager.WaitPause();
    });
    auto result = waiter.wait_for(std::chrono::milliseconds(50));
    ASSERT_EQ(std::future_status::ready, result);
}

TEST(LogManagerImplTests, DeferredNotify)
{
    ILogConfiguration configuration;
    TestLogManagerImpl logManager{configuration};
    ASSERT_TRUE(logManager.StartActivity());
    logManager.PauseActivity();
    auto waiter = std::async([&logManager]() -> void {
                      logManager.WaitPause();
                  });
    auto pausing_result = waiter.wait_for(std::chrono::milliseconds(50));
    ASSERT_EQ(std::future_status::timeout, pausing_result);
    logManager.EndActivity();
    auto subsequent = std::async([&logManager]() -> void {
        logManager.WaitPause();
    });
    auto paused_result = subsequent.wait_for(std::chrono::milliseconds(50));
    ASSERT_EQ(std::future_status::ready, paused_result);
}

TEST(LogManagerImplTests, DoesPause)
{
    ILogConfiguration configuration;
    TestLogManagerImpl logManager{configuration};
    logManager.PauseActivity();
    ASSERT_FALSE(logManager.StartActivity());
}

TEST(LogManagerImplTests, WaitOnResume)
{
    ILogConfiguration configuration;
    TestLogManagerImpl logManager{configuration};
    ASSERT_TRUE(logManager.StartActivity());
    logManager.PauseActivity();
    logManager.ResumeActivity();
    auto waiter = std::async([&logManager]() -> void {
        logManager.WaitPause();
    });
    auto activeResult = waiter.wait_for(std::chrono::milliseconds(50));
    ASSERT_EQ(std::future_status::ready, activeResult);
    logManager.EndActivity();
}

class LogManagerModuleTests : public ::testing::Test
{
   public:
    class TestModule : public IModule
    {
       public:
        TestModule(bool& initialzeCalled, bool& teardownCalled, const ILogManager*& pointerPassedToInitialize) noexcept
            :
            initializeCalled(initialzeCalled), teardownCalled(teardownCalled), addressPassedToInitialize(pointerPassedToInitialize)
        {
        }

        virtual void Initialize(ILogManager* parentManager) noexcept override
        {
            addressPassedToInitialize = parentManager;
            initializeCalled = true;
        }

        virtual void Teardown() noexcept override
        {
            teardownCalled = true;
        }

        bool& initializeCalled;
        bool& teardownCalled;
        const ILogManager*& addressPassedToInitialize;
    };

    ILogConfiguration configuration;
    TestLogManagerImpl logManager{configuration};
    const ILogManager* AddressPassedToInitialize{};
    bool InitializeCalled{};
    bool TeardownCalled{};

    void SetUp() override
    {
        logManager.m_modules.push_back(std::unique_ptr<TestModule>(new TestModule(InitializeCalled, TeardownCalled, AddressPassedToInitialize)));
    }
};

TEST_F(LogManagerModuleTests, InitializeModules_OneModuleRegistered_CallsInitialize)
{
    logManager.InitializeModules();
    ASSERT_TRUE(InitializeCalled);
}

TEST_F(LogManagerModuleTests, InitializeModules_OneModuleRegistered_LogManagerPassedIsSame)
{
    logManager.InitializeModules();
    ASSERT_EQ(&logManager, AddressPassedToInitialize);
}

TEST_F(LogManagerModuleTests, TeardownModules_OneModuleRegistered_UnregisterCalled)
{
    logManager.TeardownModules();
    ASSERT_TRUE(TeardownCalled);
}

TEST_F(LogManagerModuleTests, TeardownModules_OneModuleRegistered_SizeOfModulesIsZero)
{
    logManager.TeardownModules();
    ASSERT_EQ(logManager.m_modules.size(), size_t{0});
}

TEST(LogManagerImplTests, Constructor_DataViewerCollectionIsNotNullptr_DataViewerCollectionIsSet)
{
    ILogConfiguration configuration;
    TestHttpClient httpClient;
    TestLogManagerImpl logManager{configuration, true};
    ASSERT_NO_THROW(logManager.GetDataViewerCollection());
}
