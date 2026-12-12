//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "LogManagerFactory.hpp"
#include "LogManagerImpl.hpp"

#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <functional>
#include <iostream>
#include <memory>
#include <utility>

#include <ctime>

namespace MAT_NS_BEGIN
{
    // Leasing may create and register a new manager under the same lock.
    std::recursive_mutex ILogManagerInternal::managers_lock;
    std::set<ILogManager*> ILogManagerInternal::managers;

    /// <summary>
    /// Creates an instance of ILogManager using specified configuration.
    /// </summary>
    /// <param name="configuration">The configuration.</param>
    /// <returns>ILogManager instance</returns>
    ILogManager* LogManagerFactory::Create(ILogConfiguration& configuration,
                                           const std::shared_ptr<ILogConfiguration>& owner)
    {
        LOCKGUARD(ILogManagerInternal::managers_lock);
        auto logManager = std::make_unique<LogManagerImpl>(configuration);
        logManager->m_logConfigurationOwner = owner;
        ILogManagerInternal::managers.emplace(logManager.get());
        return logManager.release();
    }

    /// <summary>
    /// Destroys the specified ILogManager instance if it's valid.
    /// </summary>
    /// <param name="instance">The instance.</param>
    /// <returns></returns>
    status_t LogManagerFactory::Destroy(ILogManager* instance)
    {
        RegistryLock lock(ILogManagerInternal::managers_lock);
        return tryDestroy(instance, lock, nullptr, {}) ? STATUS_SUCCESS : STATUS_EFAIL;
    }

    bool LogManagerFactory::tryDestroy(ILogManager* instance, RegistryLock& lock,
                                       Registry* registry, std::string key)
    {
        if (!ILogManagerInternal::managers.count(instance))
        {
            return false;
        }

        auto manager = static_cast<LogManagerImpl*>(instance);
        if (!manager->BeginTeardown())
        {
            return false;
        }

        // Keep the lease reserved, but allow callbacks to enter the factory.
        lock.unlock();
        bool complete = false;
        MATSDK_TRY
        {
            complete = manager->CompleteTeardown();
        }
        MATSDK_CATCH(...)
        {
            complete = false;
        }
        lock.lock();
        if (!complete)
        {
            manager->EndTeardown();
            return false;
        }

        if (registry)
        {
            registry->erase(key);
        }
        ILogManagerInternal::managers.erase(instance);
        lock.unlock();
        delete instance;
        return true;
    }

    // Move guests from ROOT to the new host home
    void LogManagerFactory::rehome(const std::string& name, const std::string& host)
    {
        // copy all items from the ROOT set to their new host
        shared[ANYHOST].names.insert(name);
        // shared[ANYHOST].second->SetKey(host);
        shared[host] = std::move(shared[ANYHOST]);
        shared.erase(ANYHOST);
    }

    const ILogManager* LogManagerFactory::find(const std::string& name)
    {
        for (auto& pool : {shared, exclusive})
            for (auto& kv : pool)
            {
                if (kv.second.names.count(name))  // check set for name
                {
                    return kv.second.instance;  // found ILogManager
                }
            }
        return nullptr;
    }

    void LogManagerFactory::parseConfig(ILogConfiguration& c, std::string& name, std::string& host)
    {
        if (c.HasConfig(CFG_STR_FACTORY_NAME))
        {
            const char* n = c[CFG_STR_FACTORY_NAME];
            if (!!n)
            {
                name = n;
            }
        }

        if (c.HasConfig(CFG_MAP_FACTORY_CONFIG))
        {
            auto configValue = c[CFG_MAP_FACTORY_CONFIG];
            if (configValue.type == Variant::TYPE_OBJ)
            {
                const char* config_host = configValue[CFG_STR_FACTORY_HOST];
                if (!!config_host)
                {
                    host = config_host;
                }
            }
        }
    }

    ILogManager* LogManagerFactory::GetOwned(const std::shared_ptr<ILogConfiguration>& configuration, status_t& status)
    {
        auto manager = instance().lease(*configuration, configuration);
        status = manager ? STATUS_SUCCESS : STATUS_EFAIL;
        return manager;
    }

    bool LogManagerFactory::CanAcquireLease(ILogManager* manager)
    {
        LOCKGUARD(ILogManagerInternal::managers_lock);
        return ILogManagerInternal::managers.count(manager) &&
               static_cast<LogManagerImpl*>(manager)->CanAcquireLease();
    }

    ILogManager* LogManagerFactory::lease(ILogConfiguration& c, const std::shared_ptr<ILogConfiguration>& owner)
    {
        std::string name;
        std::string host;
        parseConfig(c, name, host);
        RegistryLock lock(ILogManagerInternal::managers_lock);
        const auto canLease = [&](const Pool& pool) {
            // Each distinct C API handle must have its own lease.
            return static_cast<LogManagerImpl*>(pool.instance)->CanAcquireLease() &&
                   (!owner || !pool.names.count(name));
        };

        // Exclusive mode
        if (host.empty())
        {
            // Exclusive hosts are being kept in their own sandbox: high chairs near the bar.
            auto pool = exclusive.find(name);
            if (pool == exclusive.end())
            {
                pool = exclusive.emplace(name, Pool{{name}, Create(c, owner)}).first;
            }
            else if (!canLease(pool->second))
            {
                return nullptr;
            }
            c[CFG_BOOL_HOST_MODE] = true;
            return pool->second.instance;
        }

        // Shared mode
        if (shared.size() && (host == ANYHOST))
        {
            // There are some items already. This guest doesn't care
            // where to go, so it goes to the first host's pool.
            auto& pool = shared.begin()->second;
            if (!canLease(pool))
            {
                return nullptr;
            }
            pool.names.insert(name);
            c[CFG_BOOL_HOST_MODE] = false;
            return pool.instance;
        }

        if (!shared.count(host))
        {
            // That's a first visitor to this ILogManager$host
            // It is going to be assoc'd with this host LogManager
            // irrespective of whether it's a host or guest
            if (shared.count(ANYHOST))
            {
                if (!canLease(shared.find(ANYHOST)->second))
                {
                    return nullptr;
                }
                rehome(name, host);
            }
            else
            {
                shared[host] = {{name}, Create(c, owner)};
            }
        }
        else
        {
            if (!canLease(shared[host]))
            {
                return nullptr;
            }
            shared[host].names.insert(name);
        }

        // If there was no module configuration supplied explicitly, then do we treat the client as host or guest?
        c[CFG_BOOL_HOST_MODE] = (name == host);
        return shared[host].instance;
    }

    bool LogManagerFactory::release(ILogConfiguration& c)
    {
        std::string name, host;
        parseConfig(c, name, host);
        return release(name, host);
    }

    bool LogManagerFactory::release(const std::string& name)
    {
        RegistryLock lock(ILogManagerInternal::managers_lock);
        return releaseShared(name, lock);
    }

    bool LogManagerFactory::releaseShared(const std::string& name, RegistryLock& lock)
    {
        for (auto pool = shared.begin(); pool != shared.end(); ++pool)
        {
            if (pool->second.names.count(name))
            {
                return releaseFrom(shared, pool, name, lock);
            }
        }
        return false;
    }

    bool LogManagerFactory::release(const std::string& name, const std::string& host)
    {
        RegistryLock lock(ILogManagerInternal::managers_lock);
        if (host.empty())
        {
            auto pool = exclusive.find(name);
            return pool != exclusive.end() && releaseFrom(exclusive, pool, name, lock);
        }

        auto pool = shared.find(host);
        if (pool != shared.end() && pool->second.names.count(name))
        {
            return releaseFrom(shared, pool, name, lock);
        }

        return releaseShared(name, lock);
    }

    bool LogManagerFactory::releaseFrom(Registry& registry, Registry::iterator pool,
                                        const std::string& name, RegistryLock& lock)
    {
        if (pool->second.names.size() == 1)
        {
            return tryDestroy(pool->second.instance, lock, &registry, pool->first);
        }
        return pool->second.names.erase(name) != 0;
    }

    void LogManagerFactory::dump()
    {
        for (const auto& items : {shared, exclusive})
        {
            for (auto& kv : items)
            {
                std::string csv;
                bool first = true;
                for (const auto& name : kv.second.names)
                {
                    if (!first)
                    {
                        csv += ",";
                    }
                    csv += name;
                    first = false;
                }
                LOG_TRACE("[%s]=[%s]", kv.first.c_str(), csv.c_str());
            }
        }
    }

    LogManagerFactory::LogManagerFactory()
    {
    }

    LogManagerFactory::~LogManagerFactory()
    {
    }

}
MAT_NS_END
