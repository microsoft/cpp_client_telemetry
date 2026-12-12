//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "mat/config.h"
#ifdef HAVE_MAT_STORAGE

#include "OfflineStorage_SQLite.hpp"
#include "ILogManager.hpp"
#include "SQLiteWrapper.hpp"
#include "StorageRecordValidation.hpp"
#include "utils/StringUtils.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <numeric>
#include <set>

namespace MAT_NS_BEGIN {

    constexpr static size_t kBlockSize = 8192;

    EventLatency NormalizePersistedLatency(int latency)
    {
        if (latency < EventLatency_Off || latency > EventLatency_Max)
        {
            return EventLatency_Normal;
        }
        return static_cast<EventLatency>(latency);
    }

    std::mutex OfflineStorage_SQLite::m_initAndShutdownLock;
    int OfflineStorage_SQLite::m_instanceCount = 0;
    bool OfflineStorage_SQLite::m_ownsTempDirectory = false;

    static std::string GetRequiredSqliteTempDirectory()
    {
#if defined(ANDROID) || defined(_WINRT_DLL)
        return GetTempDirectory();
#else
        return {};
#endif
    }

    class DbTransaction {
        SqliteDB* m_db;
        bool m_rollback = false;
        bool m_finished = false;
    public:
        bool locked;

        DbTransaction(SqliteDB* db) : m_db(db), locked(false)
        {
            if (m_db)
            {
                locked = m_db->trylock();
            }
        }

        // Discard the transaction (ROLLBACK) instead of committing it on destruction.
        void markForRollback()
        {
            m_rollback = true;
        }

        // Commit the transaction now and report whether COMMIT succeeded. On a
        // COMMIT failure the transaction is rolled back so it is never left open,
        // and false is returned so the caller does not treat undurable writes as
        // stored. After this call the destructor performs no further COMMIT/ROLLBACK.
        bool commit()
        {
            if (!locked || m_finished)
            {
                return false;
            }
            m_finished = true;
            if (m_db->unlock())
            {
                return true;
            }
            m_db->rollback();
            return false;
        }

        ~DbTransaction()
        {
            if (locked && !m_finished)
            {
                if (m_rollback)
                {
                    m_db->rollback();
                }
                else
                {
                    m_db->unlock();
                }
            }
        }
    };

    MATSDK_LOG_INST_COMPONENT_CLASS(OfflineStorage_SQLite, "EventsSDK.Storage", "Events telemetry client - OfflineStorage_SQLite class")

    static int const CURRENT_SCHEMA_VERSION = 1;
#define TABLE_NAME_EVENTS   "events"
#define TABLE_NAME_SETTINGS "settings"
#define TABLE_NAME_PACKAGES "packages"

    bool OfflineStorage_SQLite::isOpen()
    {
        if ((!m_db) || (!m_isOpened))
        {
            LOG_ERROR("Database is not open!");
            m_observer->OnStorageFailed("Database is not open");
            return false;
        }
        return true;
    }

    OfflineStorage_SQLite::OfflineStorage_SQLite(ILogManager & logManager, IRuntimeConfig& runtimeConfig, bool inMemory)
        : m_config(runtimeConfig)
        , m_logManager(logManager)
    {
        uint32_t percentage = (inMemory) ? m_config[CFG_INT_RAMCACHE_FULL_PCT] : m_config[CFG_INT_STORAGE_FULL_PCT];
        m_DbSizeLimit = (inMemory) ? static_cast<uint32_t>(m_config[CFG_INT_RAM_QUEUE_SIZE])
                : m_config.GetOfflineStorageMaximumSizeBytes();
        m_offlineStorageFileName = (inMemory) ? ":memory:" : (const char *)m_config[CFG_STR_CACHE_FILE_PATH];

        if ((percentage == 0)||(percentage > 100))
        {
            percentage = DB_FULL_NOTIFICATION_DEFAULT_PERCENTAGE; // 75%
        }
        m_DbSizeNotificationLimit = (percentage * (uint32_t)m_DbSizeLimit) / 100;
        m_DbSizeNotificationInterval = m_config[CFG_INT_STORAGE_FULL_CHECK_TIME];

        uint32_t ramSizeLimit = m_config[CFG_INT_RAM_QUEUE_SIZE];
        m_DbSizeHeapLimit = ramSizeLimit;

        const char* skipSqliteInit = m_config["skipSqliteInitAndShutdown"];
        if (skipSqliteInit != nullptr)
        {
            if (std::string(skipSqliteInit) == "true")
                m_skipInitAndShutdown = true;
        }
    }

    OfflineStorage_SQLite::~OfflineStorage_SQLite() = default;

    void OfflineStorage_SQLite::Initialize(IOfflineStorageObserver& observer)
    {
        LOCKGUARD(m_lock);
        m_observer = &observer;

        assert(!m_db);
        m_db.reset(new SqliteDB(m_skipInitAndShutdown, &m_initAndShutdownLock,
                                &m_instanceCount, &m_ownsTempDirectory));

        LOG_TRACE("Initializing offline storage: %s", m_offlineStorageFileName.c_str());
        auto sqlStartTime = GetUptimeMs();
        if (m_db->initialize(m_offlineStorageFileName, false, m_DbSizeHeapLimit,
                             GetRequiredSqliteTempDirectory()) &&
            initializeDatabase()) {
            LOG_INFO("Using configured on-disk database");
            m_observer->OnStorageOpened("SQLite/Default");
            sqlStartTime = GetUptimeMs() - sqlStartTime;
            LOG_INFO("Storage opened in %lld ms", sqlStartTime);
            m_isOpened = true;
            return;
        }

        if (recreate(1))
        {
            return;
        }

        // DB is not opened
        m_db.reset();
        m_isOpened = false;
    }

    void OfflineStorage_SQLite::Shutdown()
    {
        LOG_TRACE("Shutting down offline storage %s", m_offlineStorageFileName.c_str());
        LOCKGUARD(m_lock);
        if (m_db) {
            m_db->shutdown();
            m_db.reset();
            m_isOpened = false;
        }
    }

    void OfflineStorage_SQLite::Flush() 
    {
        LOCKGUARD(m_lock);
        if (m_db)
            m_db->flush();
    }
    
    void OfflineStorage_SQLite::Execute(std::string command)
    {
        LOCKGUARD(m_lock);
        if (m_db)
            m_db->execute(command.c_str());
    }

    bool OfflineStorage_SQLite::isValidRecord(StorageRecord const& record) const
    {
        if (!IsValidDiskStorageRecord(record)) {
            LOG_ERROR("Failed to store event %s:%s: Invalid parameters",
                tenantTokenToId(record.tenantToken).c_str(), record.id.c_str());
            m_observer->OnStorageFailed("Invalid parameters");
            return false;
        }
        return true;
    }

    bool OfflineStorage_SQLite::insertRecordUnsafe(StorageRecord const& record)
    {
        if (!SqliteStatement(*m_db, m_stmtInsertEvent_id_tenant_prio_ts_data).execute(record.id, record.tenantToken, static_cast<int>(record.latency), static_cast<int>(record.persistence), record.timestamp, record.blob))
        {
            LOG_ERROR("Failed to store event %s:%s: database write failed",
                tenantTokenToId(record.tenantToken).c_str(), record.id.c_str());
            return false;
        }
        m_DbSizeEstimate += record.id.size() + record.tenantToken.size() + record.blob.size();
        return true;
    }

    void OfflineStorage_SQLite::checkStorageSizeLimits()
    {
        if ((m_DbSizeLimit != 0) && m_config[CFG_BOOL_ENABLE_DB_DROP_IF_FULL])
        {
            // Payload estimates omit SQLite page and index overhead.
            m_DbSizeEstimate = std::max(m_DbSizeEstimate.load(), GetSize());
        }

        if ((m_DbSizeNotificationLimit != 0) && (m_DbSizeEstimate>m_DbSizeNotificationLimit))
        {
            auto now = PAL::getMonotonicTimeMs();
            if (static_cast<uint64_t>(now-m_isStorageFullNotificationSendTime) > m_DbSizeNotificationInterval)
            {
                // Notify the client that the DB is getting full, but only once in DB_FULL_CHECK_TIME_MS
                m_isStorageFullNotificationSendTime = now;
                m_DbSizeEstimate = GetSize();
                DebugEvent evt;
                evt.type = DebugEventType::EVT_STORAGE_FULL;
                evt.param1 = (100 * m_DbSizeEstimate) / m_DbSizeLimit;
                m_logManager.DispatchEvent(evt);
            }
        }

        if ((m_DbSizeLimit != 0) && (m_DbSizeEstimate > m_DbSizeLimit))
        {
            auto shouldResize = m_config[CFG_BOOL_ENABLE_DB_DROP_IF_FULL] && !m_resizing;
            if (shouldResize)
            {
                LOCKGUARD(m_resizeLock); //Serialize resize operations
                m_resizing = true;
                // A batch can exceed the limit by more than one 25% trim.
                bool madeProgress = false;
                while (m_DbSizeEstimate > m_DbSizeLimit)
                {
                    if (!ResizeDb(madeProgress) || !madeProgress)
                    {
                        break;
                    }
                }
                m_resizing = false;
            }
        }
    }

    bool OfflineStorage_SQLite::StoreRecord(StorageRecord const& record)
    {
        // TODO: [MG] - this works, but may not play nicely with several LogManager instances
        // static SqliteStatement sql_insert(*m_db, m_stmtInsertEvent_id_tenant_prio_ts_data);

        if (!isValidRecord(record)) {
            return false;
        }

        bool stored = false;
        {
            LOCKGUARD(m_lock);
            if (!m_db) {
                LOG_ERROR("Failed to store event %s:%s: Database is not open",
                    tenantTokenToId(record.tenantToken).c_str(), record.id.c_str());
                m_observer->OnStorageOpenFailed("Database is not open");
                return false;
            }
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_ERROR("Failed to store event %s:%s: Database error", tenantTokenToId(record.tenantToken).c_str(), record.id.c_str());
                m_observer->OnStorageFailed("Database error");
                return false;
            }
            if (insertRecordUnsafe(record))
            {
                // Verify the COMMIT: a COMMIT that fails must not be reported as a
                // successful store, or the caller treats an undurable write as saved.
                stored = transaction.commit();
                if (!stored)
                {
                    m_DbSizeEstimate -= std::min(m_DbSizeEstimate.load(),
                        record.id.size() + record.tenantToken.size() + record.blob.size());
                }
            }
            else
            {
                transaction.markForRollback();
            }
#else
            stored = insertRecordUnsafe(record);
#endif
        }

        if (!stored) {
            // Report the write failure after the transaction has closed, so the
            // observer callback never runs while BEGIN EXCLUSIVE is held.
            m_observer->OnStorageFailed("Database write failed");
        }

        // Run the size-limit check after the transaction, matching the original
        // per-record path (which ran it on every StoreRecord call).
        checkStorageSizeLimits();

        return stored;

    }

    size_t OfflineStorage_SQLite::StoreRecords(std::vector<StorageRecord> & records)
    {
        if (records.empty()) {
            return 0;
        }

        // Drop invalid records up front (each is reported by isValidRecord) so a
        // permanently-invalid record is discarded rather than failing the whole
        // batch. Removing them from the vector means a caller that re-queues on a
        // short return (e.g. Flush) never re-queues a poison record -- which would
        // be re-drained and re-rejected on every flush, blocking every valid record
        // behind it -- while the valid remainder stays all-or-nothing.
        records.erase(
            std::remove_if(records.begin(), records.end(),
                [this](StorageRecord const& record) { return !isValidRecord(record); }),
            records.end());

        if (records.empty()) {
            // Every record was invalid (already reported).
            return 0;
        }

        size_t addedSize = 0;
        bool committed = false;
        {
            LOCKGUARD(m_lock);
            if (!m_db) {
                LOG_ERROR("Failed to store %zu events: Database is not open", records.size());
                m_observer->OnStorageOpenFailed("Database is not open");
                return 0;
            }
            // Batch all inserts into a single transaction: one BEGIN EXCLUSIVE /
            // COMMIT (one fsync) for the whole flush instead of one per record.
            // All-or-nothing: if any insert OR the COMMIT fails the transaction is
            // rolled back, so callers (e.g. Flush) can re-queue the whole batch
            // without risking duplicate rows (the events table has no unique
            // record_id constraint).
            bool allInserted = true;
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_ERROR("Failed to store %zu events: Database error", records.size());
                m_observer->OnStorageFailed("Database error");
                return 0;
            }
#endif
            MATSDK_TRY
            {
                for (auto const& r : records) {
                    if (insertRecordUnsafe(r)) {
                        addedSize += r.id.size() + r.tenantToken.size() + r.blob.size();
                    }
                    else {
                        allInserted = false;
                        break;
                    }
                }
            }
#if HAVE_EXCEPTIONS
            MATSDK_CATCH(...)
            {
#ifdef ENABLE_LOCKING
                // DbTransaction commits on destruction by default for legacy
                // callers. An exception during a batch must explicitly roll
                // back so Flush can safely requeue the entire batch.
                transaction.markForRollback();
#endif
                // insertRecordUnsafe updates the estimate before the
                // transaction commits; undo inserts that will be rolled back.
                m_DbSizeEstimate -= std::min(m_DbSizeEstimate.load(), addedSize);
                MATSDK_THROW;
            }
#endif

#ifdef ENABLE_LOCKING
            if (allInserted) {
                // Verify the COMMIT: a COMMIT that fails (e.g. SQLITE_FULL/IOERR)
                // must not be reported as success, or Flush would drop the records
                // it already drained from memory.
                committed = transaction.commit();
            }
            else {
                transaction.markForRollback();
            }
#else
            committed = allInserted;
#endif

            if (!committed) {
                // Nothing durably stored; undo the size estimate added by the
                // (rolled-back) inserts.
                m_DbSizeEstimate -= std::min(m_DbSizeEstimate.load(), addedSize);
            }
        }

        if (!committed) {
            // The whole batch was rolled back after an insert or COMMIT failure;
            // report once.
            m_observer->OnStorageFailed("Database write failed");
        }

        // Run the size-full notification / resize check once after the batch,
        // matching the original per-record path (which ran it on every insert).
        checkStorageSizeLimits();

        return committed ? records.size() : 0;
    }

    // Debug routine to print record count in the DB
    void OfflineStorage_SQLite::printRecordCount()
    {
#ifndef NDEBUG
        for (unsigned lat = static_cast<unsigned>(EventLatency_Off); lat <= static_cast<unsigned>(EventLatency_Max); lat++)
        {
            size_t count = GetRecordCount(static_cast<EventLatency>(lat));
            UNREFERENCED_PARAMETER(count);
            LOG_TRACE("latency[%u] count=%zu", lat, count);
        }
#endif
    }

    /// <summary>
    /// Gets the and reserve records.
    /// </summary>
    /// <param name="consumer">The consumer.</param>
    /// <param name="leaseTimeMs">The lease time ms.</param>
    /// <param name="minLatency">The minimum latency.</param>
    /// <param name="maxCount">The maximum count.</param>
    /// <returns></returns>
    bool OfflineStorage_SQLite::GetAndReserveRecords(std::function<bool(StorageRecord&&)> const& consumer, unsigned leaseTimeMs, EventLatency minLatency, unsigned maxCount)
    {
        LOCKGUARD(m_lock);
        m_lastReadCount = 0;

        if (!m_db) {
            LOG_ERROR("Failed to retrieve events to send: Database is not open");
            return false;
        }

        LOG_TRACE("Retrieving max. %u%s events of latency at least %d (%s)",
            maxCount, (maxCount > 0) ? "" : " (unlimited)", minLatency, latencyToStr(static_cast<EventLatency>(minLatency)));

        /* ============================================================================================================= */
        {
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_ERROR("Failed to lock");
                return false;
            }
#endif
            SqliteStatement releaseStmt(*m_db, m_stmtReleaseExpiredEvents);

            if (!releaseStmt.execute(PAL::getUtcSystemTimeMs()))
                LOG_ERROR("Failed to release expired reserved events: Database error occurred");
            else {
                if (releaseStmt.changes() > 0) {
                    LOG_TRACE("Released %u expired reserved events", static_cast<unsigned>(releaseStmt.changes()));
                }
            }

            SqliteStatement selectStmt(*m_db, m_stmtSelectEvents);
            if (!selectStmt.select(static_cast<int>(minLatency), maxCount > 0 ? maxCount : -1)) {
                LOG_ERROR("Failed to retrieve events to send: Database error occurred, recreating database");
                recreate(204);
                return false;
            }

            std::vector<StorageRecordId> consumedIds;
            std::map<std::string, size_t> deletedData;

            StorageRecord record;
            int latency;

            while (selectStmt.getRow(record.id, record.tenantToken, latency, record.timestamp, record.retryCount, record.reservedUntil, record.blob))
            {
                record.latency = NormalizePersistedLatency(latency);
                consumedIds.push_back(record.id);
                if (!consumer(std::move(record)))
                {
                    consumedIds.pop_back();
                    break;
                }
            }

            selectStmt.reset();

            if (selectStmt.error()) {
                LOG_ERROR("Failed to search for events to send: Database error has occurred, recreating database");
                recreate(205);
                return false;
            }

            if (consumedIds.empty()) {
                return false;
            }

            LOG_TRACE("Reserving %u event(s) {%s%s} for %u milliseconds",
                static_cast<unsigned>(consumedIds.size()), consumedIds.front().c_str(), (consumedIds.size() > 1) ? ", ..." : "", leaseTimeMs);

            for (size_t i = 0; i < consumedIds.size(); i += kBlockSize)
            {
                auto count = std::min(kBlockSize, consumedIds.size() - i);
                std::vector<uint8_t> idList = packageIdList(consumedIds.begin() + i, consumedIds.begin() + i + count);
                if (!SqliteStatement(*m_db, m_stmtReserveEvents).execute(idList, PAL::getUtcSystemTimeMs() + leaseTimeMs))
                {
                    LOG_ERROR("Failed to reserve events to send: Database error occurred, recreating database");
                    recreate(207);
                    return false;
                }
            }
            m_lastReadCount = static_cast<unsigned>(consumedIds.size());
        }
        return true;
    }

    bool OfflineStorage_SQLite::IsLastReadFromMemory()
    {
        return false;
    }

    unsigned OfflineStorage_SQLite::LastReadRecordCount()
    {
        LOCKGUARD(m_lock);
        return  m_lastReadCount;
    }

    std::vector<StorageRecord> OfflineStorage_SQLite::GetRecords(bool shutdown, EventLatency minLatency, unsigned maxCount)
    {
        std::vector<StorageRecord> records;
        StorageRecord record;

        LOCKGUARD(m_lock);
        if (!isOpen()) {
            return records;
        }

        if (shutdown)
        {
            SqliteStatement selectStmt(*m_db, m_stmtSelectEventAtShutdown);
            if (selectStmt.select(static_cast<int>(minLatency), maxCount > 0 ? maxCount : -1))
            {
                int latency;
                while (selectStmt.getRow(record.id, record.tenantToken, latency, record.timestamp, record.retryCount, record.reservedUntil, record.blob))
                {
                    record.latency = NormalizePersistedLatency(latency);
                    records.push_back(record);
                }
                selectStmt.reset();
            }
        }
        else
        {
            SqliteStatement selectStmt(*m_db, m_stmtSelectEventsMinlatency);
            if (selectStmt.select(static_cast<int>(minLatency), maxCount > 0 ? maxCount : -1))
            {
                int latency;
                while (selectStmt.getRow(record.id, record.tenantToken, latency, record.timestamp, record.retryCount, record.reservedUntil, record.blob))
                {
                    record.latency = NormalizePersistedLatency(latency);
                    records.push_back(record);
                }
                selectStmt.reset();
            }
        }
        return records;
    }

    void OfflineStorage_SQLite::DeleteAllRecords()
    {
        std::string sql = "DELETE FROM "  TABLE_NAME_EVENTS ;
        Execute(sql);

    }

    void OfflineStorage_SQLite::DeleteRecords(const std::map<std::string, std::string> & whereFilter)
    {
        LOCKGUARD(m_lock);
        if (!isOpen()) {
            return;
        }

        {
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_ERROR("Failed to DeleteRecords");
                return;
            }
#endif
            // SECURITY: build a parameterized statement. Column names are taken
            // from a fixed whitelist (never from server/response data) and every
            // value is bound via sqlite3_bind_* instead of being concatenated into
            // the SQL text. This prevents untrusted values (for example kill-token
            // tenant ids carried in a collector response) from altering the
            // statement or appending additional "stacked" statements.
            enum class ColumnType { Text, Integer };
            static const std::map<std::string, ColumnType> kAllowedColumns = {
                { "record_id",    ColumnType::Text },
                { "tenant_token", ColumnType::Text },
                { "latency",      ColumnType::Integer },
                { "persistence",  ColumnType::Integer },
                { "retry_count",  ColumnType::Integer },
            };

            std::string clause;
            std::vector<std::map<std::string, std::string>::const_iterator> boundColumns;
            for (auto it = whereFilter.begin(); it != whereFilter.end(); ++it)
            {
                if (kAllowedColumns.find(it->first) == kAllowedColumns.end())
                {
                    // Fail closed: an unrecognized column cannot be honored, so
                    // delete nothing rather than running a looser predicate. This
                    // matches MemoryStorage, whose matcher treats an unknown column
                    // as "no match".
                    LOG_WARN("DeleteRecords: unrecognized filter column '%s'; nothing deleted", it->first.c_str());
                    return;
                }
                clause += clause.empty() ? "" : " AND ";
                clause += it->first;
                clause += "=?";
                boundColumns.push_back(it);
            }

            // Never run a DELETE with no predicate, which would erase the table.
            if (clause.empty())
            {
                LOG_WARN("DeleteRecords: no recognized filter columns; nothing deleted");
                return;
            }

            const std::string sql = "DELETE FROM " TABLE_NAME_EVENTS " WHERE " + clause;
            SqliteStatement stmt(*m_db, sql.c_str());
            if (stmt.handle() == nullptr)
            {
                LOG_ERROR("DeleteRecords: failed to prepare delete statement for table " TABLE_NAME_EVENTS ": %s",
                    g_sqlite3Proxy->sqlite3_errmsg(*m_db));
                return;
            }
            int idx = 1;
            for (const auto& it : boundColumns)
            {
                const std::string& value = it->second;
                int rc = SQLITE_OK;
                if (kAllowedColumns.at(it->first) == ColumnType::Text)
                {
                    rc = g_sqlite3Proxy->sqlite3_bind_text(stmt.handle(), idx,
                        value.data(), static_cast<int>(value.size()), SQLITE_STATIC);
                }
                else
                {
                    char* end = nullptr;
                    errno = 0;
                    const int64_t numeric = static_cast<int64_t>(std::strtoll(value.c_str(), &end, 10));
                    // Treat a non-numeric value for an integer column as an invalid
                    // filter and abort, rather than coercing to 0 and deleting rows
                    // that happen to match 0.
                    if (value.empty() || errno == ERANGE || end != value.c_str() + value.size())
                    {
                        LOG_WARN("DeleteRecords: invalid numeric filter value for column '%s'; nothing deleted",
                            it->first.c_str());
                        return;
                    }
                    rc = g_sqlite3Proxy->sqlite3_bind_int64(stmt.handle(), idx, numeric);
                }
                if (rc != SQLITE_OK)
                {
                    LOG_ERROR("DeleteRecords: failed to bind filter column '%s': %d (%s)",
                        it->first.c_str(), rc, g_sqlite3Proxy->sqlite3_errmsg(*m_db));
                    return;
                }
                ++idx;
            }
            if (!stmt.execute())
            {
                LOG_ERROR("DeleteRecords: failed to execute delete for table " TABLE_NAME_EVENTS);
            }
        }
    }

    void OfflineStorage_SQLite::DeleteRecords(std::vector<StorageRecordId> const& ids, HttpHeaders headers, bool& fromMemory)
    {
        UNREFERENCED_PARAMETER(fromMemory);
        UNREFERENCED_PARAMETER(headers); // could be unused

        if (ids.empty()) {
            return;
        }

        LOCKGUARD(m_lock);
        if (!m_db) {
            LOG_ERROR("Failed to delete %u sent event(s) {%s%s}: Database is not open",
                static_cast<unsigned>(ids.size()), ids.front().c_str(), (ids.size() > 1) ? ", ..." : "");
            return;
        }

        /* ============================================================================================================= */
        {
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_ERROR("Failed to DeleteRecords");
                return;
            }
#endif
            LOG_TRACE("Deleting %u sent event(s) {%s%s}...", static_cast<unsigned>(ids.size()), ids.front().c_str(), (ids.size() > 1) ? ", ..." : "");

            for (size_t i = 0; i < ids.size(); i += kBlockSize) {
                size_t count = std::min(kBlockSize, ids.size() - i);
                std::vector<uint8_t> idList = packageIdList(ids.begin() + i,
                                                            ids.begin() + i + count);
                if (!SqliteStatement(*m_db, m_stmtDeleteEvents_ids).execute(idList)) {
                    LOG_ERROR(
                            "Failed to delete %u sent event(s) {%s%s}: Database error occurred, recreating database",
                            static_cast<unsigned>(ids.size()), ids.front().c_str(),
                            (ids.size() > 1) ? ", ..." : "");
                    recreate(302);
                    return;
                }
            }
        }
    }

    void OfflineStorage_SQLite::ReleaseRecords(std::vector<StorageRecordId> const& ids, bool incrementRetryCount, HttpHeaders headers, bool& fromMemory)
    {
        UNREFERENCED_PARAMETER(fromMemory);
        UNREFERENCED_PARAMETER(headers); // could be unused

        if (ids.empty()) {
            return;
        }
        LOCKGUARD(m_lock);
        if (!m_db) {
            LOG_ERROR("Failed to release %u event(s) {%s%s}, retry count %s: Database is not open",
                static_cast<unsigned>(ids.size()), ids.front().c_str(), (ids.size() > 1) ? ", ..." : "", incrementRetryCount ? "+1" : "not changed");
            return;
        }

        {
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_ERROR("Failed to ReleaseRecords");
                return;
            }
#endif
            LOG_TRACE("Releasing %u event(s) {%s%s}, retry count %s...",
                static_cast<unsigned>(ids.size()), ids.front().c_str(), (ids.size() > 1) ? ", ..." : "", incrementRetryCount ? "+1" : "not changed");

            SqliteStatement releaseStmt(*m_db, m_stmtReleaseEvents_ids_retryCountDelta);
            for (size_t i = 0; i < ids.size(); i += kBlockSize) {
                size_t count = std::min(kBlockSize, ids.size() - i);
                std::vector<uint8_t> idList = packageIdList(ids.begin() + i, ids.begin() + i + count);
                if (!releaseStmt.execute(idList, incrementRetryCount ? 1 : 0)) {
                    LOG_ERROR(
                            "Failed to release %u event(s) {%s%s}, retry count %s: Database error occurred, recreating database",
                            static_cast<unsigned>(ids.size()), ids.front().c_str(),
                            (ids.size() > 1) ? ", ..." : "",
                            incrementRetryCount ? "+1" : "not changed");
                    recreate(403);
                    return;
                }
            }
            LOG_TRACE("Successfully released %u requested event(s), %u were not found anymore",
                releaseStmt.changes(), static_cast<unsigned>(ids.size()) - releaseStmt.changes());

            if (incrementRetryCount)
            {
                unsigned maxRetryCount = m_config.GetMaximumRetryCount();

                SqliteStatement getRowstobedeleteStmt(*m_db, m_stmtSelectEventsRetried_maxRetryCount);
                if (!getRowstobedeleteStmt.select(maxRetryCount)) {
                    LOG_ERROR("Failed to get events with exceeded retry count: Database error occurred, recreating database");
                    recreate(404);
                    return;
                }

                std::map<std::string, size_t> deletedData;
                std::string tenantToken;
                while (getRowstobedeleteStmt.getRow(tenantToken))
                {
                    deletedData[tenantToken]++;
                }

                getRowstobedeleteStmt.reset();

                SqliteStatement deleteStmt(*m_db, m_stmtDeleteEventsRetried_maxRetryCount);
                if (!deleteStmt.execute(maxRetryCount)) {
                    LOG_ERROR("Failed to delete events with exceeded retry count: Database error occurred, recreating database");
                    recreate(404);
                    return;
                }

                unsigned droppedCount = deleteStmt.changes();
                if (droppedCount > 0)
                {
                    LOG_ERROR("Deleted %u events over maximum retry count %u",
                        droppedCount, maxRetryCount);
                    m_observer->OnStorageRecordsDropped(deletedData);
                }
            }
        }

    }

    bool OfflineStorage_SQLite::StoreSetting(std::string const& name, std::string const& value)
    {
        if (name.empty()) {
            LOG_ERROR("Failed to set setting \"%s\": Name cannot be empty", name.c_str());
            return false;
        }

        LOCKGUARD(m_lock);
        if (!m_db) {
            LOG_ERROR("Failed to set setting \"%s\": Database is not open", name.c_str());
            return false;
        }

        if (!value.empty()) {
            if (!SqliteStatement(*m_db, m_stmtInsertSetting_name_value).execute(name, value)) {
                LOG_ERROR("Failed to set setting \"%s\": Database error occurred, recreating database", name.c_str());
                recreate(502);
                return false;
            }
        }
        else {
            if (!SqliteStatement(*m_db, m_stmtDeleteSetting_name).execute(name)) {
                LOG_ERROR("Failed to set setting \"%s\": Database error occurred, recreating database", name.c_str());
                recreate(503);
                return false;
            }
        }

        return true;
    }

    std::string OfflineStorage_SQLite::GetSetting(std::string const& name)
    {
        std::string result;

        if (name.empty()) {
            LOG_ERROR("Failed to get setting \"%s\": Name cannot be empty", name.c_str());
            return result;
        }

        LOCKGUARD(m_lock);
        if (!isOpen()) {
            LOG_ERROR("Oddly closed");
            return result;
        }
        {
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_WARN("Failed to get setting \"%s\"", name.c_str());
                return result;
            }
#endif
            SqliteStatement stmt(*m_db, m_stmtSelectSetting_name);
            if (!stmt.select(name)) {
                LOG_WARN("Failed to get setting \"%s\"", name.c_str());
                return result;
            }
            stmt.getOneValue(result);
        }

        return result;
    }

    bool OfflineStorage_SQLite::DeleteSetting(std::string const& name)
    {
        if (name.empty()) {
            LOG_ERROR("Failed to delete setting \"%s\": Name cannot be empty", name.c_str());
            return false;
        }
        LOCKGUARD(m_lock);
        if (!isOpen()) {
            LOG_ERROR("Oddly closed");
            return false;
        }
#ifdef ENABLE_LOCKING
        DbTransaction transaction(m_db.get());
        if (!transaction.locked)
        {
            LOG_WARN("Failed to delete setting \"%s\"", name.c_str());
            return false;
        }
#endif
        if(!SqliteStatement(*m_db, m_stmtDeleteSetting_name).execute(name))
        {
            LOG_ERROR("Failed to delete setting \"%s\": Database error occurred, recreating database", name.c_str());
            return false;
        }
        return true;
    }

    bool OfflineStorage_SQLite::recreate(unsigned failureCode)
    {
        m_observer->OnStorageFailed(toString(failureCode));

        if (m_db)
        {
            m_db->shutdown();
            // Try again with deletePrevious = true
            if (m_db->initialize(m_offlineStorageFileName, true, 0,
                                 GetRequiredSqliteTempDirectory())) {
                if (initializeDatabase()) {
                    m_observer->OnStorageOpened("SQLite/Clean");
                    LOG_INFO("Using configured on-disk database after deleting the existing one");
                    m_isOpened = true;
                    return true;
                }
                m_db->shutdown();
            }
        }

        m_isOpened = false;
        LOG_ERROR("No database could be opened");
        m_observer->OnStorageOpened("SQLite/None");
        return false;
    }

    bool OfflineStorage_SQLite::initializeDatabase()
    {
        // Processes sharing a cache file contend for BEGIN EXCLUSIVE; absorb brief contention.
        // Keep this short: teardown runs several statements and must stay well under a second.
        SqliteStatement(*m_db, "PRAGMA busy_timeout=50").select();
        SqliteStatement(*m_db, "PRAGMA auto_vacuum=FULL").select();
        SqliteStatement(*m_db, "PRAGMA journal_mode=WAL").select();
        SqliteStatement(*m_db, "PRAGMA synchronous=NORMAL").select();

        int openedDbVersion;
        {
            SqliteStatement stmt(*m_db, "PRAGMA user_version");
            if (!stmt.select() || !stmt.getRow(openedDbVersion)) { return false; }
        }

        if (openedDbVersion != CURRENT_SCHEMA_VERSION) {
            if (openedDbVersion == 0) {
                LOG_TRACE("No stored version found, assuming fresh database");
            }
            else if (openedDbVersion < CURRENT_SCHEMA_VERSION) {
                LOG_INFO("Database has older version %d, upgrading to %d",
                    openedDbVersion, CURRENT_SCHEMA_VERSION);
            }
            else {
                LOG_WARN("Database version %d is newer than current %d, erasing and replacing with new",
                    openedDbVersion, CURRENT_SCHEMA_VERSION);
                return false;
            }
            if (!SqliteStatement(*m_db,
                ("PRAGMA user_version=" + toString(CURRENT_SCHEMA_VERSION)).c_str()
            ).execute()) {
                return false;
            }
        }

        if (!SqliteStatement(*m_db,
            "CREATE TABLE IF NOT EXISTS " TABLE_NAME_EVENTS " ("
            "record_id"      " TEXT,"
            "tenant_token"   " TEXT NOT NULL,"
            "latency"        " INTEGER,"
            "persistence"    " INTEGER,"
            "timestamp"      " INTEGER,"
            "retry_count"    " INTEGER DEFAULT 0,"
            "reserved_until" " INTEGER DEFAULT 0,"
            "payload"        " BLOB"
            ")"
        ).execute()) {
            return false;
        }

        if (!SqliteStatement(*m_db,
            "CREATE INDEX IF NOT EXISTS k_latency_timestamp ON " TABLE_NAME_EVENTS
            " (latency DESC, persistence DESC, timestamp ASC)"
        ).execute()) {
            return false;
        }

        if (!SqliteStatement(*m_db,
            "CREATE TABLE IF NOT EXISTS " TABLE_NAME_SETTINGS " ("
            "name"  " TEXT,"
            "value" " TEXT,"
            " PRIMARY KEY (name))"
        ).execute()) {
            return false;
        }

        {
            SqliteStatement stmt(*m_db, "PRAGMA page_size");
            if (!stmt.select() || !stmt.getRow(m_pageSize)) { return false; }
        }

#define PREPARE_SQL(var_, stmt_) \
    if ((var_ = m_db->prepare(stmt_)) == 0) { return false; }

#ifdef ENABLE_LOCKING
        PREPARE_SQL(m_stmtBeginTransaction,
            "BEGIN IMMEDIATE");
        PREPARE_SQL(m_stmtCommitTransaction,
            "COMMIT");
        PREPARE_SQL(m_stmtRollbackTransaction,
            "ROLLBACK");
#endif

        PREPARE_SQL(m_stmtGetPageCount,
            "PRAGMA page_count");

        PREPARE_SQL(m_stmtGetRecordCount,
            "SELECT count(*) FROM " TABLE_NAME_EVENTS);
        PREPARE_SQL(m_stmtGetRecordCountBylatency,
            "SELECT count(*) FROM " TABLE_NAME_EVENTS " WHERE latency=?");

        PREPARE_SQL(m_stmtPerTenantTrimCount,
            "SELECT tenant_token FROM " TABLE_NAME_EVENTS " ORDER BY persistence ASC, timestamp ASC LIMIT MAX(1,"
            "(SELECT COUNT(record_id) FROM " TABLE_NAME_EVENTS ")"
            "* ? / 100)");
        PREPARE_SQL(m_stmtTrimEvents_percent,
                    "DELETE FROM " TABLE_NAME_EVENTS " WHERE record_id IN ("
                                                     "SELECT record_id FROM " TABLE_NAME_EVENTS " ORDER BY persistence ASC, timestamp ASC LIMIT MAX(1,"
                                                                                                "(SELECT COUNT(record_id) FROM " TABLE_NAME_EVENTS ")"
                                                                                                                                                   "* ? / 100)"
                                                                                                                                                   ")");

        PREPARE_SQL(m_stmtDeleteEvents_tenants,
                SQL_SUPPLY_PACKAGED_IDS
                "DELETE FROM " TABLE_NAME_EVENTS " WHERE tenant_token IN ids");
        PREPARE_SQL(m_stmtDeleteEvents_ids,
            SQL_SUPPLY_PACKAGED_IDS
            "DELETE FROM " TABLE_NAME_EVENTS " WHERE record_id IN ids");
        PREPARE_SQL(m_stmtReleaseExpiredEvents,
            "UPDATE " TABLE_NAME_EVENTS
            " SET reserved_until=0, retry_count=retry_count+1"
            " WHERE reserved_until<>0 AND reserved_until<=?");
        PREPARE_SQL(m_stmtSelectEvents,
            "SELECT record_id,tenant_token,latency,timestamp,retry_count,reserved_until,payload"
            " FROM " TABLE_NAME_EVENTS
            " WHERE latency>=? AND reserved_until=0"
            " ORDER BY latency DESC,persistence DESC, timestamp ASC LIMIT ?");
        PREPARE_SQL(m_stmtSelectEventAtShutdown,
            "SELECT record_id,tenant_token,latency,timestamp,retry_count,reserved_until,payload"
            " FROM " TABLE_NAME_EVENTS
            " WHERE latency>=?"
            " ORDER BY latency DESC,persistence DESC, timestamp ASC LIMIT ?");
        PREPARE_SQL(m_stmtSelectEventsMinlatency,
            "SELECT record_id,tenant_token,latency,timestamp,retry_count,reserved_until,payload"
            " FROM " TABLE_NAME_EVENTS
            " WHERE latency=(SELECT MIN(latency) FROM " TABLE_NAME_EVENTS " WHERE reserved_until=0 AND latency>=?) AND reserved_until=0"
            " ORDER BY timestamp ASC LIMIT ?");

        PREPARE_SQL(m_stmtReserveEvents,
            SQL_SUPPLY_PACKAGED_IDS
            "UPDATE " TABLE_NAME_EVENTS
            " SET reserved_until=?"
            " WHERE record_id IN ids");
        PREPARE_SQL(m_stmtReleaseEvents_ids_retryCountDelta,
            SQL_SUPPLY_PACKAGED_IDS
            "UPDATE " TABLE_NAME_EVENTS
            " SET reserved_until=0, retry_count=retry_count+?"
            " WHERE record_id IN ids AND reserved_until>0");
        PREPARE_SQL(m_stmtSelectEventsRetried_maxRetryCount,
            "SELECT tenant_token FROM " TABLE_NAME_EVENTS
            " WHERE retry_count>?");
        PREPARE_SQL(m_stmtDeleteEventsRetried_maxRetryCount,
            "DELETE FROM " TABLE_NAME_EVENTS
            " WHERE retry_count>?");
        PREPARE_SQL(m_stmtInsertEvent_id_tenant_prio_ts_data,
            "REPLACE INTO " TABLE_NAME_EVENTS " (record_id,tenant_token,latency,persistence,timestamp,payload) VALUES (?,?,?,?,?,?)");
        PREPARE_SQL(m_stmtInsertSetting_name_value,
            "REPLACE INTO " TABLE_NAME_SETTINGS " (name,value) VALUES (?,?)");
        PREPARE_SQL(m_stmtDeleteSetting_name,
            "DELETE FROM " TABLE_NAME_SETTINGS " WHERE name=?");
        PREPARE_SQL(m_stmtSelectSetting_name,
            "SELECT value FROM " TABLE_NAME_SETTINGS " WHERE name=?");

        /* Delete v1 records */
        Execute("DELETE FROM " TABLE_NAME_PACKAGES);

#undef PREPARE_SQL

        ResizeDb();
        return true;
}

    size_t OfflineStorage_SQLite::GetSize()
    {
        LOCKGUARD(m_lock);
        if (!m_db) {
            LOG_ERROR("Failed to get DB size: database is not open");
            return 0;
        }

        unsigned pageCount = 0;
        SqliteStatement pageCountStmt(*m_db, m_stmtGetPageCount);
        if (!pageCountStmt.select())
        {
            LOG_TRACE("Failed to get DB size: database is busy");
            return 0;
        }
        pageCountStmt.getRow(pageCount);
        pageCountStmt.reset();
        return size_t(pageCount) * size_t(m_pageSize);
    }

    size_t OfflineStorage_SQLite::GetRecordCountUnsafe(EventLatency latency) const
    {
        int count = 0;
        if (latency == EventLatency_Unspecified)
        {
            SqliteStatement recordCount(*m_db, m_stmtGetRecordCount);
            recordCount.select();
            recordCount.getOneValue(count);
            recordCount.reset();
        }
        else
        {
            SqliteStatement recordCount(*m_db, m_stmtGetRecordCountBylatency);
            recordCount.select(latency);
            recordCount.getOneValue(count);
            recordCount.reset();
        }
        return count;
    }

    size_t OfflineStorage_SQLite::GetRecordCount(EventLatency latency = EventLatency_Unspecified) const
    {
        LOCKGUARD(m_lock);
        if (!m_db) {
            LOG_ERROR("Failed to get DB size: database is not open");
            return 0;
        }

        return OfflineStorage_SQLite::GetRecordCountUnsafe(latency);
    }

    bool OfflineStorage_SQLite::ResizeDb()
    {
        bool madeProgress = false;
        return ResizeDb(madeProgress);
    }

    bool OfflineStorage_SQLite::ResizeDb(bool& madeProgress)
    {
        LOCKGUARD(m_lock);
        if (!m_db) {
            LOG_ERROR("Failed to resize DB: database is not open");
            return false;
        }

        size_t eventsDropped = 0;
        bool compactDatabase = false;
        const size_t previousSize = GetSize();
        m_DbSizeEstimate = previousSize;
        if (previousSize <= m_DbSizeLimit)
            return false;

        {
#ifdef ENABLE_LOCKING
            DbTransaction transaction(m_db.get());
            if (!transaction.locked)
            {
                LOG_WARN("Failed to trim database");
                return false;
            }
#endif
            auto count = GetRecordCountUnsafe(EventLatency::EventLatency_Unspecified);
            if (previousSize > 2 * m_DbSizeLimit)
            {
                LOG_TRACE("DB is too big, deleting...");
                if (!SqliteStatement(*m_db, "DELETE FROM " TABLE_NAME_EVENTS).execute())
                {
#ifdef ENABLE_LOCKING
                    transaction.markForRollback();
#endif
                    LOG_ERROR("Failed to delete events while resizing database");
                    m_observer->OnStorageFailed("Database resize failed");
                    return false;
                }
                eventsDropped = count;
                compactDatabase = true;
            }
            else
            {
                SqliteStatement trimStmt(*m_db, m_stmtTrimEvents_percent);
                if (!trimStmt.execute(25))
                {
                    // If something went wrong with trimming 25%, try more radical measure
                    LOG_TRACE("Evict all non-critical");
                    Execute("DELETE FROM " TABLE_NAME_EVENTS " WHERE persistence=1");
                }
                eventsDropped = count - GetRecordCountUnsafe(EventLatency::EventLatency_Unspecified);
                LOG_TRACE("Db resized, events dropped: %zu", eventsDropped);
                trimStmt.reset();
            }

#ifdef ENABLE_LOCKING
            if (!transaction.commit())
            {
                LOG_ERROR("Failed to commit database resize");
                m_observer->OnStorageFailed("Database resize failed");
                return false;
            }
#endif
        }

        // VACUUM cannot run inside a transaction. Reserve the full rewrite for
        // the emergency delete-all path; routine 25% trims use auto_vacuum=FULL.
        if (compactDatabase &&
            !SqliteStatement(*m_db, "VACUUM").execute())
        {
            LOG_ERROR("Failed to compact database after resize");
            m_observer->OnStorageFailed("Database resize failed");
            m_DbSizeEstimate = GetSize();
            return false;
        }

        const size_t newSize = GetSize();
        m_DbSizeEstimate = newSize;
        madeProgress = eventsDropped != 0 || (newSize != 0 && newSize < previousSize);
        DebugEvent evt(DebugEventType::EVT_DROPPED);
        evt.param1 = eventsDropped;
        evt.param2 = static_cast<size_t>(DROPPED_REASON_OFFLINE_STORAGE_OVERFLOW);
        evt.size = eventsDropped;
        m_logManager.DispatchEvent(evt);

        return true;
    }

    std::vector<uint8_t> OfflineStorage_SQLite::packageIdList(
        std::vector<std::string>::const_iterator const & begin,
        std::vector<std::string>::const_iterator const & end) const
    {
        size_t size = std::accumulate(begin, end, size_t(0), [](size_t sum, std::string const& id) -> size_t {
            return sum + id.length() + 1;
        });

        std::vector<uint8_t> result;
        result.reserve(size);

        for (auto i = begin; i != end; ++i)
        {
            std::string const & id(*i);
            uint8_t const* ptr = reinterpret_cast<uint8_t const*>(id.c_str());
            result.insert(result.end(), ptr, ptr + id.size() + 1);
        }

        return result;
    }
    
} MAT_NS_END
#endif
