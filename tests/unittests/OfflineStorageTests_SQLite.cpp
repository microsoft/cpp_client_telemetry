//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "mat/config.h"
#ifdef HAVE_MAT_STORAGE

#include "common/Common.hpp"
#include "common/MockIOfflineStorageObserver.hpp"
#include "common/MockIRuntimeConfig.hpp"
#include "utils/Utils.hpp"
#include "sqlite3.h"
#include "offline/ISqlite3Proxy.hpp"
#include "offline/OfflineStorage_SQLite.hpp"
#include <atomic>
#include <vector>
#include <stdio.h>
#include <fstream>
#include <thread>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "NullObjects.hpp"

using namespace testing;
using namespace MAT;
using namespace PAL;

char const* const TEST_STORAGE_FILENAME = "OfflineStorageTests_SQLite.db";


class OfflineStorage_SQLiteNoAutoCommit : public OfflineStorage_SQLite
{
  public:
    OfflineStorage_SQLiteNoAutoCommit(ILogManager& logManager, IRuntimeConfig& runtimeConfig, bool inMemory = false)
      : OfflineStorage_SQLite(logManager, runtimeConfig, inMemory)
    {
    }

    // Returns the number of active SQLiteDBs
    static int GetDbInstanceCount() {
      std::lock_guard<std::mutex> lock(m_initAndShutdownLock);
      return m_instanceCount;
    }

    static bool OwnsTempDirectory()
    {
        std::lock_guard<std::mutex> lock(m_initAndShutdownLock);
        return m_ownsTempDirectory;
    }

    static void SetOwnsTempDirectory(bool owns)
    {
        std::lock_guard<std::mutex> lock(m_initAndShutdownLock);
        m_ownsTempDirectory = owns;
    }

    virtual void scheduleAutoCommitTransaction()
    {
    }

    size_t DbSizeEstimate() const
    {
        return m_DbSizeEstimate.load();
    }
};

class FaultInjectingSqlite3Proxy : public ISqlite3Proxy
{
  public:
    explicit FaultInjectingSqlite3Proxy(ISqlite3Proxy& delegate)
        : m_delegate(delegate)
    {
    }

    bool failCachedStatementPrepare = false;
    bool failNextInsertStep = false;
    bool failNextShutdown = false;

    int sqlite3_bind_blob(sqlite3_stmt* stmt, int idx, void const* value, int size, void (* d)(void*)) override { return m_delegate.sqlite3_bind_blob(stmt, idx, value, size, d); }
    int sqlite3_bind_int(sqlite3_stmt* stmt, int idx, int value) override { return m_delegate.sqlite3_bind_int(stmt, idx, value); }
    int sqlite3_bind_int64(sqlite3_stmt* stmt, int idx, int64_t value) override { return m_delegate.sqlite3_bind_int64(stmt, idx, value); }
    int sqlite3_bind_text(sqlite3_stmt* stmt, int idx, char const* value, int size, void (* d)(void*)) override { return m_delegate.sqlite3_bind_text(stmt, idx, value, size, d); }
    int sqlite3_changes(sqlite3* db) override { return m_delegate.sqlite3_changes(db); }
    int sqlite3_clear_bindings(sqlite3_stmt* stmt) override { return m_delegate.sqlite3_clear_bindings(stmt); }
    int sqlite3_close(sqlite3* db) override { return m_delegate.sqlite3_close(db); }
    int sqlite3_close_v2(sqlite3* db) override { return m_delegate.sqlite3_close_v2(db); }
    void const* sqlite3_column_blob(sqlite3_stmt* stmt, int iCol) override { return m_delegate.sqlite3_column_blob(stmt, iCol); }
    int sqlite3_column_bytes(sqlite3_stmt* stmt, int iCol) override { return m_delegate.sqlite3_column_bytes(stmt, iCol); }
    int sqlite3_column_int(sqlite3_stmt* stmt, int iCol) override { return m_delegate.sqlite3_column_int(stmt, iCol); }
    int64_t sqlite3_column_int64(sqlite3_stmt* stmt, int iCol) override { return m_delegate.sqlite3_column_int64(stmt, iCol); }
    unsigned char const* sqlite3_column_text(sqlite3_stmt* stmt, int iCol) override { return m_delegate.sqlite3_column_text(stmt, iCol); }
    int sqlite3_create_function_v2(sqlite3* db, char const* zFunctionName, int nArg, int eTextRep, void* pApp,
        void (* xFunc)(sqlite3_context*, int, sqlite3_value**), void (* xStep)(sqlite3_context*, int, sqlite3_value**),
        void (* xFinal)(sqlite3_context*), void (* xDestroy)(void*)) override
    {
        return m_delegate.sqlite3_create_function_v2(db, zFunctionName, nArg, eTextRep, pApp, xFunc, xStep, xFinal, xDestroy);
    }
    char const* sqlite3_errmsg(sqlite3* db) override { return m_delegate.sqlite3_errmsg(db); }
    int sqlite3_extended_result_codes(sqlite3* db, int on) override { return m_delegate.sqlite3_extended_result_codes(db, on); }
    int sqlite3_finalize(sqlite3_stmt* stmt) override { return m_delegate.sqlite3_finalize(stmt); }
    void* sqlite3_get_auxdata(sqlite3_context* ctx, int N) override { return m_delegate.sqlite3_get_auxdata(ctx, N); }
    int sqlite3_initialize() override { return m_delegate.sqlite3_initialize(); }
    int sqlite3_open_v2(char const* file, sqlite3** pdb, int flags, char const* zvfs) override { return m_delegate.sqlite3_open_v2(file, pdb, flags, zvfs); }
    int sqlite3_prepare_v2(sqlite3* db, char const* zsql, int size, sqlite3_stmt** pstmt, char const** pztail) override
    {
        if (failCachedStatementPrepare && std::string(zsql) == "PRAGMA page_count")
        {
            failCachedStatementPrepare = false;
            *pstmt = nullptr;
            return SQLITE_ERROR;
        }

        int result = m_delegate.sqlite3_prepare_v2(db, zsql, size, pstmt, pztail);
        if (result == SQLITE_OK && std::string(zsql).find("REPLACE INTO events") != std::string::npos)
        {
            m_insertStatement = *pstmt;
        }
        return result;
    }
    int sqlite3_reset(sqlite3_stmt* stmt) override { return m_delegate.sqlite3_reset(stmt); }
    void sqlite3_result_null(sqlite3_context* ctx) override { m_delegate.sqlite3_result_null(ctx); }
    void sqlite3_result_text(sqlite3_context* ctx, char const* value, int size, void (* d)(void*)) override { m_delegate.sqlite3_result_text(ctx, value, size, d); }
    void sqlite3_set_auxdata(sqlite3_context* ctx, int N, void* data, void (* d)(void*)) override { m_delegate.sqlite3_set_auxdata(ctx, N, data, d); }
    int sqlite3_shutdown() override
    {
        if (failNextShutdown)
        {
            failNextShutdown = false;
            return SQLITE_BUSY;
        }
        return m_delegate.sqlite3_shutdown();
    }
    int sqlite3_step(sqlite3_stmt* stmt) override
    {
        if (failNextInsertStep && stmt == m_insertStatement)
        {
            failNextInsertStep = false;
            return SQLITE_IOERR;
        }
        return m_delegate.sqlite3_step(stmt);
    }
    int64_t sqlite3_soft_heap_limit64(int64_t N) override { return m_delegate.sqlite3_soft_heap_limit64(N); }
    void const* sqlite3_value_blob(sqlite3_value* value) override { return m_delegate.sqlite3_value_blob(value); }
    int sqlite3_value_bytes(sqlite3_value* value) override { return m_delegate.sqlite3_value_bytes(value); }
    sqlite3_vfs* sqlite3_vfs_find(char const* zVfsName) override { return m_delegate.sqlite3_vfs_find(zVfsName); }
    void sqlite3_wal_checkpoint(sqlite3* db) override { m_delegate.sqlite3_wal_checkpoint(db); }

  private:
    ISqlite3Proxy& m_delegate;
    sqlite3_stmt* m_insertStatement = nullptr;
};

class Sqlite3ProxySwap
{
  public:
    explicit Sqlite3ProxySwap(ISqlite3Proxy& replacement)
        : m_original(g_sqlite3Proxy)
    {
        g_sqlite3Proxy = &replacement;
    }

    ~Sqlite3ProxySwap()
    {
        g_sqlite3Proxy = m_original;
    }

  private:
    ISqlite3Proxy* m_original;
};


struct OfflineStorageTests_SQLite : public Test
{
    StrictMock<MockIRuntimeConfig>                      configMock;
    StrictMock<MockIOfflineStorageObserver>             observerMock;
    ILogManager *                                       logManager;
    std::unique_ptr<OfflineStorage_SQLiteNoAutoCommit>  offlineStorage;
    std::string                                         storageFilename;
    bool                                                storageInitialized = false;

    virtual void SetUp() override
    {
        static NullLogManager nullLogManager;
        logManager = &nullLogManager;

        storageFilename = MAT::GetAppLocalTempDirectory() + TEST_STORAGE_FILENAME;
        configMock["cacheFilePath"] = storageFilename;
    }

    virtual void TearDown() override
    {
        shutdownAndRemoveFile();
    }

    void initializeStorage(bool configureMaxSize = true)
    {
        if (configureMaxSize)
        {
            EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes()).WillRepeatedly(Return(UINT_MAX));
        }

        storageInitialized = true;
        offlineStorage.reset(new OfflineStorage_SQLiteNoAutoCommit(*logManager, configMock));

        EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Default"))
            .RetiresOnSaturation();
        offlineStorage->Initialize(observerMock);
    }

    void shutdownAndRemoveFile()
    {
        if (storageInitialized)
        {
            storageInitialized = false;
            offlineStorage->Shutdown();
            EXPECT_THAT(fileExists(storageFilename), true);
            ::remove(storageFilename.c_str());
            EXPECT_THAT(fileExists(storageFilename), false);
            // WAL mode can leave -wal/-shm/-journal companions behind; remove them too
            // so they don't leak into other tests that reuse the same storage filename.
            for (const char* suffix : { "-wal", "-shm", "-journal" })
            {
                ::remove((storageFilename + suffix).c_str());
            }
        }
    }

    static bool fileExists(std::string const& filename)
    {
        return std::ifstream(filename).good();
    }
};

class TestRecordConsumer {
  public:
    operator std::function<bool(StorageRecord&&)>()
    {
        // *INDENT-OFF* Uncrustify mangles this lambda's syntax a lot
        return [=](StorageRecord&& record) -> bool {
            if (records.size() >= maxCount) {
                return false;
            }
            records.push_back(record);
            return true;
        };
        // *INDENT-ON*
    }
    size_t                     maxCount = SIZE_MAX;
    std::vector<StorageRecord> records;
};


TEST_F(OfflineStorageTests_SQLite, InitializeAndShutdownCreateFileThatCanBeDeleted)
{
    initializeStorage();
}

TEST_F(OfflineStorageTests_SQLite, CachedStatementPrepareFailureRecreatesDatabase)
{
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes()).WillRepeatedly(Return(UINT_MAX));
    storageInitialized = true;
    offlineStorage.reset(new OfflineStorage_SQLiteNoAutoCommit(*logManager, configMock));

    FaultInjectingSqlite3Proxy proxy(*g_sqlite3Proxy);
    proxy.failCachedStatementPrepare = true;
    Sqlite3ProxySwap swap(proxy);

    EXPECT_CALL(observerMock, OnStorageFailed("1"));
    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Clean"));
    offlineStorage->Initialize(observerMock);

    EXPECT_THAT(offlineStorage->GetSize(), Gt(size_t{0}));
}

TEST_F(OfflineStorageTests_SQLite, ConcurrentAccessAndShutdownAreSerialized)
{
    initializeStorage();
    EXPECT_CALL(observerMock, OnStorageOpenFailed("Database is not open"))
        .Times(AnyNumber());
    EXPECT_CALL(observerMock, OnStorageFailed("Database is not open"))
        .Times(AnyNumber());

    std::atomic<bool> start{ false };
    std::atomic<unsigned> writerProgress{ 0 };
    std::atomic<unsigned> readerProgress{ 0 };

    std::thread writer([&]() {
        while (!start.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        for (unsigned i = 0; i < 200; ++i)
        {
            offlineStorage->StoreRecord({
                "concurrent-" + std::to_string(i),
                "token",
                EventLatency_Normal,
                EventPersistence_Normal,
                static_cast<int64_t>(i + 1),
                {} });
            writerProgress.store(i + 1, std::memory_order_release);
        }
    });

    std::thread reader([&]() {
        while (!start.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        for (unsigned i = 0; i < 200; ++i)
        {
            (void)offlineStorage->GetRecords(false, EventLatency_Off, 1);
            readerProgress.store(i + 1, std::memory_order_release);
        }
    });

    start.store(true, std::memory_order_release);
    while (writerProgress.load(std::memory_order_acquire) == 0 ||
           readerProgress.load(std::memory_order_acquire) == 0)
    {
        std::this_thread::yield();
    }

    offlineStorage->Shutdown();
    writer.join();
    reader.join();
}

TEST_F(OfflineStorageTests_SQLite, StorageRecordConstructorSetsAllFields)
{
    initializeStorage();
    StorageRecord record{ "guid", "token", EventLatency_RealTime, EventPersistence_Critical, INT64_MIN + 1, { 5, 4, 3, 2, 1 }, 77, INT64_MAX - 1 };
    EXPECT_THAT(record.id, StrEq("guid"));
    EXPECT_THAT(record.tenantToken, StrEq("token"));
    EXPECT_THAT(record.latency, EventLatency_RealTime);
    EXPECT_THAT(record.timestamp, INT64_MIN + 1);
    EXPECT_THAT(record.blob, StorageBlob({ 5, 4, 3, 2, 1 }));
    EXPECT_THAT(record.retryCount, 77);
    EXPECT_THAT(record.reservedUntil, INT64_MAX - 1);
}

TEST_F(OfflineStorageTests_SQLite, FailedInsertDoesNotPersistOrIncreaseSizeEstimate)
{
    FaultInjectingSqlite3Proxy proxy(*g_sqlite3Proxy);
    Sqlite3ProxySwap swap(proxy);
    initializeStorage();

    StorageRecord const failedRecord{ "failed", "token", EventLatency_Normal, EventPersistence_Normal, 1, { 1, 2, 3 } };
    StorageRecord const storedRecord{ "stored", "token", EventLatency_Normal, EventPersistence_Normal, 2, { 4, 5, 6, 7 } };
    size_t const initialSizeEstimate = offlineStorage->DbSizeEstimate();

    proxy.failNextInsertStep = true;
    EXPECT_CALL(observerMock, OnStorageFailed("Database write failed"));
    EXPECT_THAT(offlineStorage->StoreRecord(failedRecord), false);
    EXPECT_THAT(offlineStorage->GetRecordCount(EventLatency_Unspecified), 0);
    EXPECT_THAT(offlineStorage->DbSizeEstimate(), initialSizeEstimate);

    ASSERT_THAT(offlineStorage->StoreRecord(storedRecord), true);
    EXPECT_THAT(offlineStorage->DbSizeEstimate(), initialSizeEstimate + storedRecord.id.size() + storedRecord.tenantToken.size() + storedRecord.blob.size());

    TestRecordConsumer consumer;
    ASSERT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, storedRecord.id);
}

TEST_F(OfflineStorageTests_SQLite, GetAndReservedReturnsStoredRecord)
{
    initializeStorage();
    StorageRecord record{ "guid", "token", EventLatency_Normal, EventPersistence_Normal, 1, { 5, 4, 3, 2, 1 } };
    ASSERT_THAT(offlineStorage->StoreRecord(record), true);
    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, record.id);
    EXPECT_THAT(consumer.records[0].tenantToken, record.tenantToken);
    EXPECT_THAT(consumer.records[0].latency, record.latency);
    EXPECT_THAT(consumer.records[0].timestamp, record.timestamp);
    EXPECT_THAT(consumer.records[0].blob, record.blob);
    EXPECT_THAT(consumer.records[0].retryCount, 0);
    EXPECT_THAT(consumer.records[0].reservedUntil, 0);
}

TEST_F(OfflineStorageTests_SQLite, MalformedPersistedLatencyFallsBackToNormal)
{
    initializeStorage();
    offlineStorage->Execute(
        "INSERT INTO events "
        "(record_id,tenant_token,latency,persistence,timestamp,payload) "
        "VALUES ('malformed-latency','token',987,1,1,X'010203')");

    auto records = offlineStorage->GetRecords(false, EventLatency_Off);
    ASSERT_THAT(records.size(), 1);
    EXPECT_THAT(records[0].id, "malformed-latency");
    EXPECT_THAT(records[0].latency, EventLatency_Normal);
    EXPECT_THAT(records[0].blob, StorageBlob({ 1, 2, 3 }));

    TestRecordConsumer consumer;
    EXPECT_THAT(
        offlineStorage->GetAndReserveRecords(
            consumer, 100000, EventLatency_Off),
        true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, "malformed-latency");
    EXPECT_THAT(consumer.records[0].latency, EventLatency_Normal);
    EXPECT_THAT(consumer.records[0].blob, StorageBlob({ 1, 2, 3 }));
}

TEST_F(OfflineStorageTests_SQLite, StoreRecordsBatchStoresAllRecords)
{
    initializeStorage();
    std::vector<StorageRecord> batch;
    const size_t kCount = 8;
    for (size_t i = 0; i < kCount; i++)
    {
        batch.push_back({ "g" + std::to_string(i), "token", EventLatency_Normal,
            EventPersistence_Normal, static_cast<int64_t>(i + 1), { static_cast<uint8_t>(i) } });
    }

    // Every record in the batch is stored and individually retrievable. (The
    // single-transaction batching is a performance optimization verified by
    // benchmarking; this test covers the batch's storage correctness.)
    EXPECT_THAT(offlineStorage->StoreRecords(batch), kCount);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), kCount);
    for (size_t i = 0; i < kCount; i++)
    {
        std::string expectedId = "g" + std::to_string(i);
        bool found = false;
        for (auto const& r : consumer.records)
        {
            if (r.id == expectedId) { found = true; break; }
        }
        EXPECT_TRUE(found) << "record " << expectedId << " was not retrieved";
    }
}

TEST_F(OfflineStorageTests_SQLite, StoreRecordsBatchDropsInvalidAndStoresValid)
{
    initializeStorage();
    std::vector<StorageRecord> batch = {
        { "g1", "token", EventLatency_Normal, EventPersistence_Normal, 1, { 1 } }, // valid
        { "g2", "token", EventLatency_Normal, EventPersistence_Normal, 0, { 2 } }, // invalid: timestamp <= 0
    };

    // The invalid record is reported once during validation.
    EXPECT_CALL(observerMock, OnStorageFailed("Invalid parameters"));

    // A permanently-invalid record is dropped (reported once) and the valid
    // remainder is still stored. One bad record can never wedge the batch or, via
    // a caller that re-queues on a short return (e.g. Flush), block the queue.
    EXPECT_THAT(offlineStorage->StoreRecords(batch), static_cast<size_t>(1));

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), static_cast<size_t>(1));
    EXPECT_THAT(consumer.records[0].id, "g1");
}

TEST_F(OfflineStorageTests_SQLite, ReservedRecordIsNotReturned)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid3", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_Unspecified, 1), true);
    ASSERT_THAT(consumer.records.size(), 1);
    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
}

TEST_F(OfflineStorageTests_SQLite, DeletedRecordsAreNotReturned)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid3", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    HttpHeaders test;
    bool fromMemory = false;
    offlineStorage->DeleteRecords({"guid1", "guid3"}, test, fromMemory);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid2"));
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsRejectsTenantTokenSqlInjection)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenB", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);

    // A malicious tenant_token value attempting stacked SQL (OR 1=1 / DROP TABLE).
    // It must be treated as a literal tenant_token value that matches nothing.
    const std::string malicious = "x\" OR 1=1; DROP TABLE events; --";
    offlineStorage->DeleteRecords({{"tenant_token", malicious}});

    // The events table must still exist and no rows should have been deleted.
    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsEmptyFilterDeletesNothing)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenB", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);

    // An empty filter has no predicate; it must fail closed (delete nothing)
    // rather than erase the entire table.
    offlineStorage->DeleteRecords({});

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsInvalidNumericFilterDeletesNothing)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenB", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);

    // A non-numeric value for an integer column (here an injection attempt) must
    // be rejected as an invalid filter, not coerced to 0 and used to match rows.
    // Both stored records have retry_count = 0, so a coerced "0" would wrongly
    // delete them; fail-closed behavior leaves both intact.
    for (const std::string& invalid : {
        std::string("0 OR 1=1"), std::string("9223372036854775808"),
        std::string("-9223372036854775809"), std::string(" "),
        std::string(""), std::string("0\0trailing", 10)})
    {
        offlineStorage->DeleteRecords({{"retry_count", invalid}});
    }

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsByNumericColumnDeletesOnlyMatching)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenB", EventLatency_RealTime, EventPersistence_Normal, 1, {}}), true);

    // A well-typed numeric filter is bound as int64 and must delete only matching
    // rows -- this exercises the positive integer-bind path (not just rejection).
    offlineStorage->DeleteRecords({{"latency", std::to_string(static_cast<int>(EventLatency_Normal))}});

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid2"));
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsMultiColumnFilterDeletesOnlyRowsMatchingAll)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenA", EventLatency_RealTime, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid3", "tokenB", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);

    // Multiple whitelisted columns are combined with AND. Only the row matching
    // BOTH tenant_token=tokenA AND latency=Normal (guid1) must be deleted; guid2
    // (tokenA but RealTime) and guid3 (Normal but tokenB) must survive.
    offlineStorage->DeleteRecords({{"tenant_token", "tokenA"},
                                   {"latency", std::to_string(static_cast<int>(EventLatency_Normal))}});

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsByTenantTokenDeletesOnlyMatching)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenB", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);

    offlineStorage->DeleteRecords({{"tenant_token", "tokenA"}});

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid2"));
}

TEST_F(OfflineStorageTests_SQLite, DeleteRecordsFailsClosedOnUnrecognizedColumn)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "tokenA", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "tokenB", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);

    // An unrecognized column cannot be honored. Like MemoryStorage's matcher,
    // the delete must fail closed (remove nothing) rather than drop the column
    // and run a looser predicate.
    offlineStorage->DeleteRecords({{"not_a_column", "x"}});
    offlineStorage->DeleteRecords({{"tenant_token", "tokenA"}, {"not_a_column", "x"}});

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
}

TEST_F(OfflineStorageTests_SQLite, ReservedRecordsAreReleasedAfterTimeout)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid1", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid2", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 5000, EventLatency_Unspecified, 1), true);
    ASSERT_THAT(consumer.records.size(), 1);
    consumer.records.clear();

    // The first record remains reserved, so the second call returns the other record.
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 5000, EventLatency_Unspecified, 1), true);
    ASSERT_THAT(consumer.records.size(), 1);
    consumer.records.clear();

    auto records = offlineStorage->GetRecords(true, EventLatency_Unspecified, 0);
    ASSERT_THAT(records.size(), 2);
    for (auto const& record : records)
    {
        EXPECT_GT(record.reservedUntil, 1);
    }

    // Simulate lease expiry without depending on wall-clock sleeps or CI scheduling.
    offlineStorage->Execute("UPDATE events SET reserved_until=1");
    records = offlineStorage->GetRecords(true, EventLatency_Unspecified, 0);
    ASSERT_THAT(records.size(), 2);
    for (auto const& record : records)
    {
        EXPECT_EQ(record.reservedUntil, 1);
    }

    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 1000), true);
    ASSERT_THAT(consumer.records.size(), 2);
    EXPECT_THAT(consumer.records[0].retryCount, 1);
    EXPECT_THAT(consumer.records[1].retryCount, 1);
}

TEST_F(OfflineStorageTests_SQLite, GetAndReserveRecordsReservesRecordsSortedByTimestamp)
{
    initializeStorage();
    StorageRecord unsortedRecords[] = {
        { "guid-6", "token", EventLatency_Normal, EventPersistence_Normal, 3, {11} },
        { "guid-1", "token", EventLatency_Normal, EventPersistence_Normal, 4, {22} },
        { "guid-5", "token", EventLatency_Normal, EventPersistence_Normal, 1, {33} },
        { "guid-4", "token", EventLatency_Normal, EventPersistence_Normal, 2, {44} },
        { "guid-3", "token", EventLatency_Normal, EventPersistence_Normal, 6, {55} },
        { "guid-2", "token", EventLatency_Normal, EventPersistence_Normal, 5, {66} }
    };

    for (auto const& r : unsortedRecords) {
        ASSERT_THAT(offlineStorage->StoreRecord(r), true);
    }

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, EventLatency_Unspecified, 3), true);
    ASSERT_THAT(consumer.records.size(), 3);
    EXPECT_THAT(consumer.records[0].timestamp, 1);
    EXPECT_THAT(consumer.records[1].timestamp, 2);
    EXPECT_THAT(consumer.records[2].timestamp, 3);

    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000), true);
    ASSERT_THAT(consumer.records.size(), 3);
    EXPECT_THAT(consumer.records[0].timestamp, 4);
    EXPECT_THAT(consumer.records[1].timestamp, 5);
    EXPECT_THAT(consumer.records[2].timestamp, 6);
}

TEST_F(OfflineStorageTests_SQLite, GetAndReserveRecordsReturnsOnlyHighestPriority)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-11", "token1", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-12", "token1", EventLatency_Normal, EventPersistence_Normal, 2, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-13", "token1", EventLatency_RealTime, EventPersistence_Critical,   3, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-21", "token2", EventLatency_Normal, EventPersistence_Normal, 4, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-22", "token2", EventLatency_RealTime, EventPersistence_Critical,   5, {}}), true);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, EventLatency_RealTime), true);
    ASSERT_THAT(consumer.records.size(), 2);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid-13"));
    EXPECT_THAT(consumer.records[1].id, StrEq("guid-22"));
}

TEST_F(OfflineStorageTests_SQLite, GetAndReserveRecordsReturnsLowerPriorityIfHighestReserved)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-11", "token1", EventLatency_RealTime, EventPersistence_Critical,   1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-12", "token1", EventLatency_Normal, EventPersistence_Normal, 2, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-13", "token1", EventLatency_Normal, EventPersistence_Normal, 3, {}}), true);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, EventLatency_RealTime), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid-11"));
    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, EventLatency_Normal), true);
    ASSERT_THAT(consumer.records.size(), 2);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid-12"));
    EXPECT_THAT(consumer.records[1].id, StrEq("guid-13"));
}

TEST_F(OfflineStorageTests_SQLite, GetAndReserveRecordsReservesOnlyReturnedRecordsWhenLimited)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-1", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-2", "token", EventLatency_Normal, EventPersistence_Normal, 2, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-3", "token", EventLatency_Normal, EventPersistence_Normal, 3, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-4", "token", EventLatency_Normal, EventPersistence_Normal, 4, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-5", "token", EventLatency_Normal, EventPersistence_Normal, 5, {}}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"guid-6", "token", EventLatency_Normal, EventPersistence_Normal, 6, {}}), true);

    // limiting by consumer
    TestRecordConsumer limitedConsumer;
    limitedConsumer.maxCount = 2;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(limitedConsumer, 10000), true);
    ASSERT_THAT(limitedConsumer.records.size(), 2);
    EXPECT_THAT(limitedConsumer.records[0].id, StrEq("guid-1"));
    EXPECT_THAT(limitedConsumer.records[1].id, StrEq("guid-2"));

    // limiting by maxCount in getAndReserveRecords
    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, EventLatency_Normal, 2), true);
    ASSERT_THAT(consumer.records.size(), 2);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid-3"));
    EXPECT_THAT(consumer.records[1].id, StrEq("guid-4"));

    // still can reserve not consumed records
    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000), true);
    ASSERT_THAT(consumer.records.size(), 2);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid-5"));
    EXPECT_THAT(consumer.records[1].id, StrEq("guid-6"));
}

TEST_F(OfflineStorageTests_SQLite, ReleaseRecordsMakesThemAvailableAgain)
{
    initializeStorage();
    StorageRecord record{ "guid", "token", EventLatency_Normal, EventPersistence_Normal, 1, {11} };
    ASSERT_THAT(offlineStorage->StoreRecord(record), true);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].retryCount, 0);
    HttpHeaders test;
    bool fromMemory = false;
    offlineStorage->ReleaseRecords({ "guid" }, false, test, fromMemory);

    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].retryCount, 0);
}

TEST_F(OfflineStorageTests_SQLite, ReleaseRecordsIncrementsRetryCount)
{
    initializeStorage();
    StorageRecord record{ "guid", "token", EventLatency_Normal, EventPersistence_Normal, 1, {11} };
    ASSERT_THAT(offlineStorage->StoreRecord(record), true);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].retryCount, 0);

    EXPECT_CALL(configMock, GetMaximumRetryCount())
        .WillOnce(Return(2));
    HttpHeaders test;
    bool fromMemory = false;
    offlineStorage->ReleaseRecords({ "guid" }, true, test, fromMemory);

    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].retryCount, 1);
}

TEST_F(OfflineStorageTests_SQLite, ReleaseUnreservedRecordsDoesntIncrementRetryCount)
{
    initializeStorage();
    StorageRecord record{ "guid", "token", EventLatency_Normal, EventPersistence_Normal, 1, {11} };
    ASSERT_THAT(offlineStorage->StoreRecord(record), true);

    EXPECT_CALL(configMock, GetMaximumRetryCount())
        .WillOnce(Return(2));
    HttpHeaders test;
    bool fromMemory = false;
    offlineStorage->ReleaseRecords({ "guid" }, true, test, fromMemory);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].retryCount, 0);
}

TEST_F(OfflineStorageTests_SQLite, ReleaseRecordsDeletesRecordsOverMaxRetryCount)
{
    initializeStorage();
    ASSERT_THAT(offlineStorage->StoreRecord({ "guid",  "token", EventLatency_RealTime, EventPersistence_Critical, 1, {11} }), true);
    ASSERT_THAT(offlineStorage->StoreRecord({ "guid2", "token", EventLatency_Normal, EventPersistence_Normal, 1, {22} }), true);

    TestRecordConsumer consumer;
    int const MaxRetryCount = 5;
    EXPECT_CALL(configMock, GetMaximumRetryCount())
        .Times(MaxRetryCount + 1).WillRepeatedly(Return(MaxRetryCount));

    for (int i = 0; i <= MaxRetryCount; ++i) {
        consumer.records.clear();
        EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_RealTime), true);
        ASSERT_THAT(consumer.records.size(), 1);
        EXPECT_THAT(consumer.records[0].retryCount, i);
        std::map<std::string, size_t> dropedRecord;
        dropedRecord["token"] = 1;
        EXPECT_CALL(observerMock, OnStorageRecordsDropped(dropedRecord))
            .Times((i == MaxRetryCount) ? 1 : 0);
        HttpHeaders test;
        bool fromMemory = false;
        offlineStorage->ReleaseRecords({ "guid" }, true, test, fromMemory);
    }

    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_Normal), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid2"));
    EXPECT_THAT(consumer.records[0].retryCount, 0);
}

TEST_F(OfflineStorageTests_SQLite, GetAndReserveRecordsReturnsRecordsSortedByTimestamp)
{
    initializeStorage();
    StorageRecord unsortedRecords[] = {
        { "guid-6", "token3", EventLatency_Normal, EventPersistence_Normal,    3, {11} },
        { "guid-1", "token5", EventLatency_RealTime, EventPersistence_Critical, 4, {22} },
        { "guid-5", "token4", EventLatency_Max, EventPersistence_Critical,2, {33} },
        { "guid-4", "token2", EventLatency_Normal, EventPersistence_Normal, 1, {44} },
        { "guid-3", "token1", EventLatency_Max, EventPersistence_Critical, 6, {55} },
        { "guid-2", "token6", EventLatency_Max, EventPersistence_Critical, 5, {66} }
    };

    for (auto const& r : unsortedRecords) {
        ASSERT_THAT(offlineStorage->StoreRecord(r), true);
    }

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_Max), true);
    ASSERT_THAT(consumer.records.size(), 3);
    EXPECT_THAT(consumer.records[0].id, StrEq("guid-5"));
    EXPECT_THAT(consumer.records[1].id, StrEq("guid-2"));
    EXPECT_THAT(consumer.records[2].id, StrEq("guid-3"));
}

// Timing tests do not make sense in debug builds.
#ifdef NDEBUG

TEST_F(OfflineStorageTests_SQLite, StoreThousandEventsTakesLessThanASecond)
{
    initializeStorage();
    auto startTimeMs = PAL::getMonotonicTimeMs();

    std::vector<StorageRecord> records;
    records.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        records.push_back({std::to_string(i), "token", EventLatency_Normal, EventPersistence_Normal, 1, {}});
    }
    EXPECT_THAT(offlineStorage->StoreRecords(records), 1000u);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, EventLatency_Normal, 1000), true);
    EXPECT_THAT(consumer.records.size(), 1000);

    auto endTimeMs = PAL::getMonotonicTimeMs();
    uint64_t deltaMaxMs = 1000;
    EXPECT_THAT(endTimeMs - startTimeMs, Le(deltaMaxMs));
}

#endif  // NDEBUG

TEST_F(OfflineStorageTests_SQLite, OnInvalidFilename)
{
    initializeStorage();
    offlineStorage->Shutdown();

    std::string origCacheFilePath = (const char *)configMock[CFG_STR_CACHE_FILE_PATH];
    ::remove(origCacheFilePath.c_str());

    configMock[CFG_STR_CACHE_FILE_PATH] = "/\\/*/[]\\\\";

    offlineStorage.reset(new OfflineStorage_SQLiteNoAutoCommit(*logManager, configMock));
    EXPECT_CALL(observerMock, OnStorageFailed("1"));
    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/None"));
    offlineStorage->Initialize(observerMock);

    EXPECT_THAT(fileExists(origCacheFilePath), false);
    EXPECT_THAT(fileExists(configMock[CFG_STR_CACHE_FILE_PATH]), false);

    // Recreate for destructor
    std::ofstream(origCacheFilePath, std::ios::out);
}

TEST_F(OfflineStorageTests_SQLite, InitializeDeletesFileAndCreatesNewIfFailed)
{
    initializeStorage();
    shutdownAndRemoveFile();

    {
        std::ofstream ofs(storageFilename, std::ofstream::out);
        ofs << "Garbage";
        ofs.close();
    }

    EXPECT_CALL(observerMock, OnStorageFailed("1"));
    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Clean"));
    offlineStorage->Initialize(observerMock);
    storageInitialized = true;
}

//--- Generated tests

class GoodRecordsTests : public OfflineStorageTests_SQLite,
                         public WithParamInterface<StorageRecord>
{
};

TEST_P(GoodRecordsTests, RecordStoredAndRetrievedCorrectly)
{
    initializeStorage();
    StorageRecord const& record = GetParam();
    ASSERT_THAT(offlineStorage->StoreRecord(record), true);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, record.latency), true);
    ASSERT_THAT(consumer.records.size(), 1);
    auto storedRecord = consumer.records[0];

    EXPECT_THAT(storedRecord.id, record.id);
    EXPECT_THAT(storedRecord.tenantToken, record.tenantToken);
    EXPECT_THAT(storedRecord.latency, record.latency);
    EXPECT_THAT(storedRecord.timestamp, record.timestamp);
    EXPECT_THAT(storedRecord.blob, record.blob);
    EXPECT_THAT(storedRecord.retryCount, record.retryCount);
    EXPECT_THAT(storedRecord.reservedUntil, record.reservedUntil);
}

TEST_P(GoodRecordsTests, RecordStoredAndRetrievedCorrectlyAfterDbReopen)
{
    initializeStorage();
    StorageRecord const& record = GetParam();
    ASSERT_THAT(offlineStorage->StoreRecord(record), true);
    offlineStorage->Shutdown();
    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Default"))
        .RetiresOnSaturation();
    offlineStorage->Initialize(observerMock);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000, record.latency), true);
    ASSERT_THAT(consumer.records.size(), 1);
    auto storedRecord = consumer.records[0];

    EXPECT_THAT(storedRecord.id, record.id);
    EXPECT_THAT(storedRecord.tenantToken, record.tenantToken);
    EXPECT_THAT(storedRecord.latency, record.latency);
    EXPECT_THAT(storedRecord.timestamp, record.timestamp);
    EXPECT_THAT(storedRecord.blob, record.blob);
    EXPECT_THAT(storedRecord.retryCount, record.retryCount);
    EXPECT_THAT(storedRecord.reservedUntil, record.reservedUntil);
}

class BadRecordsTests : public OfflineStorageTests_SQLite,
                        public WithParamInterface<StorageRecord>
{
};

TEST_P(BadRecordsTests, BadRecordStoredIsNotFoundInDb)
{
    initializeStorage();
    StorageRecord const& record = GetParam();
    EXPECT_CALL(observerMock, OnStorageFailed("Invalid parameters"));
    ASSERT_THAT(offlineStorage->StoreRecord(record), false);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 10000), false);
    ASSERT_THAT(consumer.records.size(), 0);
}

StorageRecord GOOD_RECORDS[] = {
    { "{ guid-\"' ", "tenant -to\"ken'", EventLatency_Normal, EventPersistence_Normal, INT64_MAX, StorageBlob{ 1, 2, 3, 4, 5, 6, 7 } },
    { "guid",        "tenant-token",     EventLatency_Max, EventPersistence_Critical, 1, StorageBlob(1024 * 1024, uint8_t(7)) },
    { "guid",        "tenant-token",     EventLatency_Off, EventPersistence_Normal, 1, {} }
};

StorageRecord BAD_RECORDS[] = {
    { "",     "tenant-token", EventLatency_Normal, EventPersistence_Normal,                2, { 1, 2, 3 } },
    { "guid", "",             EventLatency_Normal, EventPersistence_Normal,                2, { 1, 2, 3 } },
    { "guid", "tenant-token", EventLatency_Unspecified, EventPersistence_Normal,            1, {} },
    { "guid", "tenant-token", EventLatency_Normal, EventPersistence_Normal,            -1, {} }
};

INSTANTIATE_TEST_SUITE_P(OfflineStorageTests_SQLite, GoodRecordsTests, ::testing::ValuesIn(GOOD_RECORDS));
INSTANTIATE_TEST_SUITE_P(OfflineStorageTests_SQLite, BadRecordsTests,  ::testing::ValuesIn(BAD_RECORDS));

//--- Settings tests

TEST_F(OfflineStorageTests_SQLite, AbsentSettingsAreRerturnedAsEmpty)
{
    initializeStorage();
    EXPECT_THAT(offlineStorage->GetSetting("Some dummy setting name"), StrEq(""));
    EXPECT_THAT(offlineStorage->GetSetting("Another setting name"), StrEq(""));
}

TEST_F(OfflineStorageTests_SQLite, StoredSettingsSurviveDbReopen)
{
    initializeStorage();
    offlineStorage->StoreSetting("setting 1", "Value for setting 1");
    offlineStorage->StoreSetting("setting 2", "Value for setting 2");
    offlineStorage->StoreSetting("setting 3", "Value for setting 3");
    EXPECT_THAT(offlineStorage->GetSetting("setting 3"), StrEq("Value for setting 3"));
    EXPECT_THAT(offlineStorage->GetSetting("setting 1"), StrEq("Value for setting 1"));
    EXPECT_THAT(offlineStorage->GetSetting("setting 2"), StrEq("Value for setting 2"));

    offlineStorage->Shutdown();
    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Default"));
    offlineStorage->Initialize(observerMock);

    EXPECT_THAT(offlineStorage->GetSetting("setting 3"), StrEq("Value for setting 3"));
    EXPECT_THAT(offlineStorage->GetSetting("setting 1"), StrEq("Value for setting 1"));
    EXPECT_THAT(offlineStorage->GetSetting("setting 2"), StrEq("Value for setting 2"));
}

TEST_F(OfflineStorageTests_SQLite, UpdatedSettingsAreCorrectlyStored)
{
    initializeStorage();
    offlineStorage->StoreSetting("setting 1", "Value for setting 1");
    offlineStorage->StoreSetting("setting 2", "Value for setting 2");

    offlineStorage->Shutdown();
    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Default"));
    offlineStorage->Initialize(observerMock);

    EXPECT_THAT(offlineStorage->GetSetting("setting 1"), StrEq("Value for setting 1"));
    EXPECT_THAT(offlineStorage->GetSetting("setting 2"), StrEq("Value for setting 2"));
    offlineStorage->StoreSetting("setting 1", "");
    offlineStorage->StoreSetting("setting 2", "Value for setting 2 [UPDATED]");
    EXPECT_THAT(offlineStorage->GetSetting("setting 1"), StrEq(""));
    EXPECT_THAT(offlineStorage->GetSetting("setting 2"), StrEq("Value for setting 2 [UPDATED]"));
}

TEST_F(OfflineStorageTests_SQLite, APICallsAreHarmlessAfterStorageIsShutdown)
{
    initializeStorage();
    offlineStorage->Shutdown();

    EXPECT_CALL(observerMock, OnStorageFailed("Database is not open"));
    EXPECT_CALL(observerMock, OnStorageOpenFailed("Database is not open"));
    offlineStorage->Shutdown();
    HttpHeaders test;
    bool fromMemory = false;
    offlineStorage->DeleteRecords({ "1", "2", "" }, test, fromMemory);
    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), false);
    fromMemory = false;
    offlineStorage->ReleaseRecords({ "1", "2", "" }, true, test, fromMemory);
    offlineStorage->StoreRecord({"guid-1", "token", EventLatency_Normal, EventPersistence_Normal, 1, {}});
    offlineStorage->StoreSetting("name", "value");
    EXPECT_THAT(offlineStorage->GetSetting("name"), StrEq(""));

    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Default"));
    offlineStorage->Initialize(observerMock);
}

TEST_F(OfflineStorageTests_SQLite, ExceededStorageSizeCausesDbToDropOldestEventsWithLowestPriority)
{
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes()).WillRepeatedly(Return(5 * 1024 * 1024)); // 5M
    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = true;
    initializeStorage(false);

    ASSERT_THAT(offlineStorage->StoreRecord({"oldest with high prio", "token", EventLatency_RealTime, EventPersistence_Critical,   1, StorageBlob(1024 * 1024)}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"oldest with mid prio1", "token", EventLatency_Normal, EventPersistence_Normal, 2, StorageBlob(1024 * 1024)}), true); // X
    ASSERT_THAT(offlineStorage->StoreRecord({"some more mid prio e1", "token", EventLatency_Normal, EventPersistence_Normal, 3, StorageBlob(1024 * 1024)}), true);
    ASSERT_THAT(offlineStorage->StoreRecord({"oldest with low prio ", "token", EventLatency_Normal, EventPersistence_Normal,    4, StorageBlob(1024 * 1024)}), true); // X

    std::map<std::string, size_t> trimedRecord;
    trimedRecord["token"] = 3;
    // This should exceed storage size and trigger resize
    // EXPECT_CALL(observerMock, OnStorageTrimmed(trimedRecord));
    ASSERT_THAT(offlineStorage->StoreRecord({"newest with low prio", "token", EventLatency_Normal, EventPersistence_Normal, 5, StorageBlob(1024 * 1024)}), true); // X

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_RealTime), true);
    ASSERT_THAT(consumer.records.size(), 1);
    EXPECT_THAT(consumer.records[0].id, StrEq("oldest with high prio"));
    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_Normal), true);
    ASSERT_THAT(consumer.records.size(), 3);
    EXPECT_THAT(consumer.records[0].id, StrEq("some more mid prio e1"));
    consumer.records.clear();
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000, EventLatency_Normal), false);
    ASSERT_THAT(consumer.records.size(), 0);
}

TEST_F(OfflineStorageTests_SQLite, ResizeDbCompactsThePhysicalDatabase)
{
    constexpr size_t maximumSize = 5 * 1024 * 1024;
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes())
        .WillRepeatedly(Return(maximumSize));
    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = true;
    initializeStorage(false);

    std::vector<StorageRecord> records;
    for (int i = 0; i < 12; ++i)
    {
        records.push_back({
            "record-" + std::to_string(i),
            "token",
            EventLatency_Normal,
            EventPersistence_Normal,
            i + 1,
            StorageBlob(1024 * 1024) });
    }

    ASSERT_THAT(offlineStorage->StoreRecords(records), records.size());
    EXPECT_LE(offlineStorage->GetSize(), maximumSize);
}

TEST_F(OfflineStorageTests_SQLite, BatchStorageLimitRequiresMultipleTrims)
{
    constexpr size_t maximumSize = 5 * 1024 * 1024;
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes())
        .WillRepeatedly(Return(maximumSize));
    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = true;
    initializeStorage(false);

    std::vector<StorageRecord> records;
    for (int i = 0; i < 15; ++i)
    {
        records.push_back({
            "record-" + std::to_string(i),
            "token",
            EventLatency_Normal,
            EventPersistence_Normal,
            i + 1,
            StorageBlob(512 * 1024) });
    }

    ASSERT_THAT(offlineStorage->StoreRecords(records), records.size());
    EXPECT_LE(offlineStorage->GetSize(), maximumSize);
    EXPECT_GT(offlineStorage->GetRecordCount(EventLatency_Unspecified), size_t { 0 });
}

TEST_F(OfflineStorageTests_SQLite, BatchStorageLimitKeepsTrimmingWhenOnlyRecordCountDrops)
{
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(storageFilename.c_str(), &db), SQLITE_OK);
    const int result = sqlite3_exec(db, "PRAGMA page_size=65536; PRAGMA auto_vacuum=FULL; VACUUM;", nullptr, nullptr, nullptr);
    const int closeResult = sqlite3_close(db);
    ASSERT_EQ(result, SQLITE_OK);
    ASSERT_EQ(closeResult, SQLITE_OK);

    constexpr size_t maximumSize = 512 * 1024;
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes()).WillRepeatedly(Return(maximumSize));
    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = false;
    initializeStorage(false);

    std::vector<StorageRecord> records;
    for (int i = 0; i < 40; ++i)
    {
        records.emplace_back("small-" + std::to_string(i), "token", EventLatency_Normal,
            EventPersistence_Normal, i + 1, StorageBlob(1));
    }
    records.emplace_back("large", "token", EventLatency_Normal,
        EventPersistence_Normal, 41, StorageBlob(4 * 65536));
    ASSERT_EQ(offlineStorage->StoreRecords(records), records.size());

    const size_t oversized = offlineStorage->GetSize();
    ASSERT_GT(oversized, maximumSize);
    ASSERT_LE(oversized, 2 * maximumSize);
    ASSERT_TRUE(offlineStorage->ResizeDb());
    ASSERT_LT(offlineStorage->GetRecordCount(EventLatency_Unspecified), records.size());
    ASSERT_EQ(offlineStorage->GetSize(), oversized);

    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = true;
    std::vector<StorageRecord> next{{"next", "token", EventLatency_Normal,
        EventPersistence_Normal, 42, StorageBlob(1)}};
    ASSERT_EQ(offlineStorage->StoreRecords(next), 1u);
    EXPECT_LE(offlineStorage->GetSize(), maximumSize);
}

TEST_F(OfflineStorageTests_SQLite, StorageLimitIncludesLargePageOverhead)
{
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(storageFilename.c_str(), &db), SQLITE_OK);
    const int result = sqlite3_exec(db, "PRAGMA page_size=65536; PRAGMA auto_vacuum=FULL; VACUUM;", nullptr, nullptr, nullptr);
    const int closeResult = sqlite3_close(db);
    ASSERT_EQ(result, SQLITE_OK);
    ASSERT_EQ(closeResult, SQLITE_OK);

    constexpr size_t maximumSize = 1024 * 1024 - 1;
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes())
        .WillRepeatedly(Return(maximumSize));
    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = true;
    configMock[CFG_INT_STORAGE_FULL_PCT] = 75;
    configMock[CFG_INT_STORAGE_FULL_CHECK_TIME] = 5000;
    initializeStorage(false);

    const size_t initialSize = offlineStorage->GetSize();
    ASSERT_LT(initialSize, maximumSize);
    for (int i = 0; i < 5; ++i)
    {
        const std::string id = "record-" + std::to_string(i);
        const std::string token = "token";
        ASSERT_TRUE(offlineStorage->StoreRecord({
            id,
            token,
            EventLatency_Normal,
            EventPersistence_Normal,
            i + 1,
            StorageBlob(maximumSize - initialSize - id.size() - token.size()) }));
        ASSERT_LE(offlineStorage->GetSize(), maximumSize) << "record " << i;
    }
}

TEST_F(OfflineStorageTests_SQLite, TrimmingAlwaysDropsAtLeastOneEvent)
{
    EXPECT_CALL(configMock, GetOfflineStorageMaximumSizeBytes())
        .WillRepeatedly(Return(100 * 1024)); // 100 KB
    configMock[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] = true;
    initializeStorage(false);

    std::map<std::string, size_t> trimedRecord;
    trimedRecord["token"] = 1;
    // EXPECT_CALL(observerMock, OnStorageTrimmed(trimedRecord));

    ASSERT_THAT(offlineStorage->StoreRecord({"old", "token", EventLatency_Normal, EventPersistence_Normal, 1, StorageBlob(33 * 1024)}), true); // X
    ASSERT_THAT(offlineStorage->StoreRecord({"mid", "token", EventLatency_Normal, EventPersistence_Normal, 2, StorageBlob(33 * 1024)}), true);
    // The next call triggers the trimming (after the insertion is done) and
    // removes the oldest event marked with X above.
    ASSERT_THAT(offlineStorage->StoreRecord({"new", "token", EventLatency_Normal, EventPersistence_Normal, 3, StorageBlob(33 * 1024)}), true);

    TestRecordConsumer consumer;
    EXPECT_THAT(offlineStorage->GetAndReserveRecords(consumer, 100000), true);
    ASSERT_THAT(consumer.records.size(), 2);
    EXPECT_THAT(consumer.records[0].id, StrEq("mid"));
    EXPECT_THAT(consumer.records[1].id, StrEq("new"));
}

TEST_F(OfflineStorageTests_SQLite, SqliteDbInstancesAreCounted)
{
    OfflineStorage_SQLiteNoAutoCommit offline2(*logManager, configMock, true);
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 0);
    initializeStorage();
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 1);
    shutdownAndRemoveFile();
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 0);

    EXPECT_CALL(observerMock, OnStorageOpened("SQLite/Default"));
    offline2.Initialize(observerMock);
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 1);
    initializeStorage();
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 2);
    offline2.Shutdown();
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 1);
    shutdownAndRemoveFile();
    EXPECT_EQ(offlineStorage->GetDbInstanceCount(), 0);
}

TEST_F(OfflineStorageTests_SQLite, DestructionWithoutShutdownClosesDatabase)
{
    initializeStorage();
    EXPECT_EQ(OfflineStorage_SQLiteNoAutoCommit::GetDbInstanceCount(), 1);

    storageInitialized = false;
    offlineStorage.reset();

    EXPECT_EQ(OfflineStorage_SQLiteNoAutoCommit::GetDbInstanceCount(), 0);
    EXPECT_THAT(fileExists(storageFilename), true);
    ::remove(storageFilename.c_str());
    for (const char* suffix : { "-wal", "-shm", "-journal" })
    {
        ::remove((storageFilename + suffix).c_str());
    }
}

TEST_F(OfflineStorageTests_SQLite, FailedShutdownRetainsOwnedTempDirectoryUntilRetry)
{
    ASSERT_EQ(nullptr, sqlite3_temp_directory);
    sqlite3_temp_directory = sqlite3_mprintf("%s", MAT::GetAppLocalTempDirectory().c_str());
    ASSERT_NE(nullptr, sqlite3_temp_directory);
    char* const ownedTempDirectory = sqlite3_temp_directory;
    OfflineStorage_SQLiteNoAutoCommit::SetOwnsTempDirectory(true);

    FaultInjectingSqlite3Proxy proxy(*g_sqlite3Proxy);
    Sqlite3ProxySwap proxySwap(proxy);
    initializeStorage();
    proxy.failNextShutdown = true;

    shutdownAndRemoveFile();

    EXPECT_EQ(0, OfflineStorage_SQLiteNoAutoCommit::GetDbInstanceCount());
    EXPECT_TRUE(OfflineStorage_SQLiteNoAutoCommit::OwnsTempDirectory());
    EXPECT_EQ(ownedTempDirectory, sqlite3_temp_directory);

    initializeStorage();
    shutdownAndRemoveFile();

    EXPECT_FALSE(OfflineStorage_SQLiteNoAutoCommit::OwnsTempDirectory());
    EXPECT_EQ(nullptr, sqlite3_temp_directory);
}

#if !defined(_WIN32)
// SECURITY: the offline cache buffers pending telemetry/audit events, so it must
// not be world-readable. SQLite creates the file 0644 by default; SQLiteWrapper
// tightens it to 0600 after open, and the -wal/-journal companions inherit that
// mode from the main database file. POSIX-only (mode bits are meaningless on
// Windows, where access is governed by NTFS ACLs).
TEST_F(OfflineStorageTests_SQLite, CacheFileCreatedOwnerReadWriteOnly)
{
    initializeStorage();

    struct stat st;
    ASSERT_EQ(0, ::stat(storageFilename.c_str(), &st)) << "cache database file was not created";
    EXPECT_EQ(static_cast<mode_t>(S_IRUSR | S_IWUSR), static_cast<mode_t>(st.st_mode & 0777))
        << "offline cache database must be created 0600, not world-readable";

    // Any WAL/journal/shm companion that exists must not grant group or other access
    // (SQLite derives their permissions from the main database file's mode).
    for (const char* suffix : { "-wal", "-journal", "-shm" })
    {
        struct stat cst;
        const std::string companion = storageFilename + suffix;
        if (::stat(companion.c_str(), &cst) == 0)
        {
            EXPECT_EQ(0, static_cast<int>(cst.st_mode & (S_IRWXG | S_IRWXO)))
                << "companion file " << suffix << " must not be group/world accessible";
        }
    }
}

// A cache written by an older SDK (or left behind after a crash) can have the
// database and companion files already on disk with the old world-readable 0644
// mode; SQLite only derives 0600 for companions it creates itself. Opening the
// storage must re-tighten both the database and any pre-existing companion.
TEST_F(OfflineStorageTests_SQLite, ExistingFilesAreTightenedOnOpen)
{
    initializeStorage();
    offlineStorage->Shutdown();
    storageInitialized = false;

    // Simulate an old cache: loosen the database and plant a leftover -wal at 0644.
    const mode_t loose = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH; // 0644
    ASSERT_EQ(0, ::chmod(storageFilename.c_str(), loose));
    const std::string wal = storageFilename + "-wal";
    std::ofstream(wal, std::ios::binary);          // empty leftover companion
    ASSERT_EQ(0, ::chmod(wal.c_str(), loose));

    // Reopen -- the open path must re-tighten both files.
    initializeStorage();

    struct stat st;
    ASSERT_EQ(0, ::stat(storageFilename.c_str(), &st));
    EXPECT_EQ(0, static_cast<int>(st.st_mode & (S_IRWXG | S_IRWXO)))
        << "reopened database must be tightened to 0600";

    struct stat wst;
    if (::stat(wal.c_str(), &wst) == 0)
    {
        EXPECT_EQ(0, static_cast<int>(wst.st_mode & (S_IRWXG | S_IRWXO)))
            << "pre-existing -wal companion must be tightened to 0600";
    }
}
#endif
#endif
