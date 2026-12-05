//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//

#ifndef OFFLINESTORAGEHANDLER_HPP
#define OFFLINESTORAGEHANDLER_HPP

#include "pal/PAL.hpp"
#include "IOfflineStorage.hpp"
#include "IOfflineStorageProvider.hpp"

#include "api/IRuntimeConfig.hpp"
#include "ILogManager.hpp"
#include "pal/TaskDispatcher.hpp"

#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <string>

#include "KillSwitchManager.hpp"
#include "ClockSkewManager.hpp"

namespace MAT_NS_BEGIN {

    class OfflineStorageHandler final : public IOfflineStorage, public IOfflineStorageObserver
    {
    public:
        OfflineStorageHandler(ILogManager& logManager, IRuntimeConfig& runtimeConfig, ITaskDispatcher& taskDispatcher);
        OfflineStorageHandler(ILogManager& logManager, IRuntimeConfig& runtimeConfig,
            ITaskDispatcher& taskDispatcher, std::shared_ptr<IOfflineStorageProvider> storageProvider);
        virtual ~OfflineStorageHandler() override;
        virtual void Initialize(IOfflineStorageObserver& observer) override;
        virtual void Shutdown() override;
        bool IsShutdownPending() const;
        virtual void Flush() override;
        virtual bool StoreRecord(StorageRecord const& record) override;
        virtual size_t StoreRecords(std::vector<StorageRecord> & records) override;
        virtual bool GetAndReserveRecords(std::function<bool(StorageRecord&&)> const& consumer, unsigned leaseTimeMs, EventLatency minLatency = EventLatency_Unspecified, unsigned maxCount = 0) override;

        virtual bool IsLastReadFromMemory() override;
        virtual unsigned LastReadRecordCount() override;

        virtual void DeleteRecords(const std::map<std::string, std::string> & whereFilter) override;
        virtual void DeleteRecords(std::vector<StorageRecordId> const& ids, HttpHeaders headers, bool& fromMemory) override;
        virtual void DeleteAllRecords() override;
        virtual void ReleaseRecords(std::vector<StorageRecordId> const& ids, bool incrementRetryCount, HttpHeaders headers, bool& fromMemory) override;

        virtual bool StoreSetting(std::string const& name, std::string const& value) override;
        virtual std::string GetSetting(std::string const& name) override;
        virtual bool DeleteSetting(std::string const& name) override;

        virtual size_t GetSize() override;
        virtual size_t GetRecordCount(EventLatency latency = EventLatency_Unspecified) const override;

        virtual size_t GetRemainingRecordCountForShutdown() const override;

        virtual std::vector<StorageRecord> GetRecords(bool shutdown, EventLatency minLatency = EventLatency_Unspecified, unsigned maxCount = 0) override;
        virtual bool ResizeDb() override;

        virtual void OnStorageOpened(std::string const& type) override;
        virtual void OnStorageFailed(std::string const& reason) override;
        virtual void OnStorageOpenFailed(std::string const& reason) override;
        virtual void OnStorageTrimmed(std::map<std::string, size_t> const& numRecords) override;
        virtual void OnStorageRecordsDropped(std::map<std::string, size_t> const& numRecords) override;
        virtual void OnStorageRecordsRejected(std::map<std::string, size_t> const& numRecords) override;
        virtual void OnStorageRecordsSaved(size_t numRecords) override;

    protected:
        void DeleteRecordsByKeys(const std::list<std::string> & keys);

        IOfflineStorageObserver   * m_observer;
        ILogManager &               m_logManager;
        std::string                 m_databasePath;
        IRuntimeConfig&             m_config;
        ITaskDispatcher&            m_taskDispatcher;
        std::shared_ptr<IOfflineStorageProvider> m_storageProvider;
        
        KillSwitchManager           m_killSwitchManager;
        ClockSkewManager            m_clockSkewManager;

        bool isKilled(StorageRecord const& record);

        std::mutex                             m_flushLock;
        class FlushState;
        class OperationGuard;
        class ScheduledFlushTask;
        class TeardownGuard;
        std::shared_ptr<FlushState>            m_flushState;

        std::shared_ptr<IOfflineStorage>       m_offlineStorageMemory;
        std::shared_ptr<IOfflineStorage>       m_offlineStorageDisk;

        std::atomic<bool>                      m_readFromMemory;
        std::atomic<unsigned>                  m_lastReadCount;

        std::atomic<bool>                      m_shutdownStarted;
        unsigned                               m_memoryDbSize;
        unsigned                               m_memoryDbSizeNotificationLimit;
        unsigned                               m_queryDbSize;
        uint32_t                               m_cacheMemorySizeLimitInBytes;
        bool                                   m_isStorageFullNotificationSend;

    protected:
        MATSDK_LOG_DECL_COMPONENT_CLASS();

    private:
        bool BeginTeardown();
        bool TryShutdown();
        void ReportIncompleteShutdown();
        void QueueScheduledFlush();
        bool FlushImpl();
        bool IsBatchedStorageFlushEnabled();
        void ReportInvalidDiskRecord(StorageRecord const& record);
        size_t StoreRecordsIndividually(std::vector<StorageRecord>& records, bool& complete);
        size_t ReturnRecordsToMemory(std::vector<StorageRecord> const& records);

    };


} MAT_NS_END

#endif
