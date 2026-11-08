//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
#include "PAL.hpp"

#include "ILogManager.hpp"
#include "ISemanticContext.hpp"
#include "Version.hpp"
#include "utils/StringUtils.hpp"

#include <algorithm>
#include <list>
#include <memory>
#include <new>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>

#include <iostream>
#include <sstream>
#include <fstream>

#include <iomanip>

#include <stdarg.h>

#include "utils/Utils.hpp"
#include <sys/types.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <unistd.h>
#include <time.h>
#ifdef __linux__
#include <sys/syscall.h>   /* For SYS_xxx definitions */
#endif

#endif

#if defined(_WIN32) || defined(_WIN64)
#include <IPHlpApi.h>
#include <Objbase.h>
#pragma comment(lib, "Ole32.Lib")   /* CoCreateGuid */
#include <oacr.h>
#include <windows.h>
#include "utils/WindowsUtils.hpp"
#endif

#if defined(ANDROID) && defined(HAVE_MAT_LOGGING)
#include <android/log.h>
#endif

#include <ctime>

namespace PAL_NS_BEGIN {

#if defined(_WIN32) || defined(_WIN64)
    namespace
    {
        using GetSystemTimeAsFileTimeProc = VOID (WINAPI*)(LPFILETIME);

        GetSystemTimeAsFileTimeProc getPreciseSystemTimeAsFileTime() noexcept
        {
            static std::once_flag once;
            static GetSystemTimeAsFileTimeProc proc = nullptr;
            std::call_once(once, [] {
                HMODULE kernel32 = ::GetModuleHandleW(L"kernel32.dll");
                if (kernel32 != nullptr)
                {
                    proc = MAT::GetWindowsProcAddress<GetSystemTimeAsFileTimeProc>(
                        kernel32, "GetSystemTimePreciseAsFileTime");
                }
            });
            return proc;
        }

        void getSystemTimeAsFileTime(FILETIME& fileTime) noexcept
        {
            if (auto preciseProc = getPreciseSystemTimeAsFileTime())
            {
                preciseProc(&fileTime);
            }
            else
            {
                ::GetSystemTimeAsFileTime(&fileTime);
            }
        }
    }
#endif

    PlatformAbstractionLayer& GetPAL() noexcept
    {
        // Deliberately never destroyed. PAL::shutdown() (called from
        // LogManagerImpl::FlushAndTeardown()) must find this object's members
        // still alive, but PAL is constructed lazily on first use, so whether
        // this function-local static is destroyed before or after that
        // teardown call depends on runtime timing, not source order -- if it
        // is destroyed first, shutdown() releases shared_ptr members of an
        // already-destroyed object (a downstream consumer observed this as
        // intermittent EXC_BAD_ACCESS in ~shared_ptr<ISystemInformation> at
        // process exit). Static storage avoids that ordering hazard without a
        // process-lifetime heap allocation; shutdown() performs the resource
        // teardown explicitly.
        alignas(PlatformAbstractionLayer) static unsigned char storage[sizeof(PlatformAbstractionLayer)];
        static PlatformAbstractionLayer* pal = ::new (storage) PlatformAbstractionLayer();
        return *pal;
    }

	 MATSDK_LOG_INST_COMPONENT_CLASS(PlatformAbstractionLayer, "MATSDK.PAL", "MSTel client - platform abstraction layer")

    /**
     * Sleep for certain duration of milliseconds
     */
    void PlatformAbstractionLayer::sleep(unsigned delayMs) const noexcept
    {
#ifdef _WIN32
        ::Sleep(delayMs);
#else
        std::this_thread::sleep_for(ms(delayMs));
#endif
    }

    namespace detail {

#ifdef NDEBUG
        LogLevel g_logLevel = LogLevel::Error;
#else
        LogLevel g_logLevel = LogLevel::Detail;
#endif

#define DBG_BUFFER_LEN      2048

#ifdef HAVE_MAT_LOGGING
        std::recursive_mutex          debugLogMutex;
        std::string                   debugLogPath;
        std::unique_ptr<std::fstream> debugLogStream;
        bool                          isLoggingInited = false;
        uint64_t                      debugLogEpoch = 0;

        bool log_init(bool isTraceEnabled, const std::string& traceFolderPath, uint64_t& epoch)
        {
            std::lock_guard<std::recursive_mutex> lock(debugLogMutex);
            epoch = 0;
            if (!isTraceEnabled)
            {
                isLoggingInited = false;
                return false;
            }

            // Check if the path exists
#if defined(_WIN32) || defined(_WIN64)
            DWORD fileAttr = GetFileAttributesA(traceFolderPath.c_str());
            bool pathExists = (fileAttr != INVALID_FILE_ATTRIBUTES && (fileAttr & FILE_ATTRIBUTE_DIRECTORY));
#else
            bool pathExists = (access(traceFolderPath.c_str(), F_OK) != -1);
#endif
            // Check if the path contains ".."
            bool containsParentDirectory = (traceFolderPath.find("..") != std::string::npos);

            if (!pathExists || containsParentDirectory)
            {
                isLoggingInited = false;
                return false;
            }

            std::string requestedPath = traceFolderPath;
            if (requestedPath.back() != '/' && requestedPath.back() != '\\')
            {
                requestedPath += "/";
            }
            requestedPath += "mat-debug-";
            requestedPath += std::to_string(MAT::GetCurrentProcessId());
            requestedPath += ".log";

            if (!debugLogStream || debugLogPath != requestedPath)
            {
                isLoggingInited = false;
                debugLogStream.reset();
                debugLogPath = std::move(requestedPath);
                auto stream = std::unique_ptr<std::fstream>(new std::fstream());
                stream->open(debugLogPath, std::fstream::out);
                if (!stream->is_open())
                {
                    return false;
                }
                debugLogStream = std::move(stream);
            }

            if (++debugLogEpoch == 0)
            {
                ++debugLogEpoch;
            }
            epoch = debugLogEpoch;
            isLoggingInited = true;
            return true;
        }

        bool log_init(bool isTraceEnabled, const std::string& traceFolderPath)
        {
            uint64_t epoch;
            return log_init(isTraceEnabled, traceFolderPath, epoch);
        }

        const std::unique_ptr<std::fstream>& getDebugLogStream() noexcept
        {
            return debugLogStream;
        }

        const std::string& getDebugLogPath() noexcept
        {
            return debugLogPath;
        }

        void log_done()
        {
            std::lock_guard<std::recursive_mutex> lock(debugLogMutex);
            debugLogStream.reset();
            isLoggingInited = false;
        }

        void log_done(uint64_t epoch)
        {
            std::lock_guard<std::recursive_mutex> lock(debugLogMutex);
            if (epoch != 0 && epoch == debugLogEpoch)
            {
                debugLogStream.reset();
                isLoggingInited = false;
            }
        }
#else
        bool log_init(bool /*isTraceEnabled*/, const std::string& /*traceFolderPath*/, uint64_t& epoch)
        {
            epoch = 0;
            return false;
        }

        void log_done(uint64_t /*epoch*/)
        {
        }
#endif

#if !defined(_WIN32) && defined(__linux__)
#ifdef HAVE_MAT_LOGGING
        static std::mutex m;
        static std::map<std::thread::id, pid_t> threads;
        static long int gettid()
        {
            std::lock_guard<std::mutex> l(m);
            long int tid = syscall(SYS_gettid);
            threads[std::this_thread::get_id()] = tid;
            return tid;
        }
#endif
#else
#define     gettid()       std::this_thread::get_id()
#endif

        void log(LogLevel level, char const* component, char const* fmt, ...)
        {
#if defined(ANDROID) && defined(HAVE_MAT_LOGGING) && !defined(ANDROID_SUPPRESS_LOGCAT)
            {
                static android_LogPriority androidPriorities[] = {
                    ANDROID_LOG_UNKNOWN,
                    ANDROID_LOG_ERROR,
                    ANDROID_LOG_WARN,
                    ANDROID_LOG_INFO,
                    ANDROID_LOG_DEBUG
                };
                android_LogPriority prio = ANDROID_LOG_ERROR;
                if (level > 0 && level < 5) {
                    prio = androidPriorities[level];
                }
                va_list ap;
                va_start(ap, fmt);
                __android_log_vprint(prio,
                                     component,
                                     fmt,
                                     ap);
                va_end(ap);
            }
#endif
#ifdef HAVE_MAT_LOGGING
            std::lock_guard<std::recursive_mutex> lock(debugLogMutex);
            if (!isLoggingInited)
                return;

            static char const levels[] = "?EWID";
            char buffer[2048] = { 0 };

#ifdef _WIN32
            SYSTEMTIME st;
            ::GetSystemTime(&st);

            // *INDENT-OFF* ::ApiFuncName() misunderstood as object access continuation twice,
            //              std::min<size_t> misunderstood as comparison operators

            int len = ::sprintf_s(buffer, "%04u-%02u-%02u %02u:%02u:%02u.%03u T#%u <%c> [%s] ",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                static_cast<unsigned int>(::GetCurrentThreadId()), levels[level], component);

            va_list args;
            va_start(args, fmt);
            len += ::vsprintf_s(buffer + len, sizeof(buffer) - len, fmt, args);
            va_end(args);

            buffer[std::min<size_t>(len + 0, sizeof(buffer) - 2)] = '\n';
            buffer[std::min<size_t>(len + 1, sizeof(buffer) - 1)] = '\0';
#ifdef HAVE_MAT_WIN_LOG
            // Log to debug log file if enabled
            if (debugLogStream && debugLogStream->good())
            {
                (*debugLogStream) << buffer;
                // flush is not very efficient, but needed to get realtime file updates
                debugLogStream->flush();
            }
#else
            ::OutputDebugStringA(buffer);
#endif //HAVE_MAT_WIN_LOG
#else
            auto now = std::chrono::system_clock::now();
            int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
            auto in_time_t = std::chrono::system_clock::to_time_t(now);
            std::stringstream ss;
            struct tm timeNow;
            localtime_r(&in_time_t, &timeNow);
            ss << std::setw(4) << (timeNow.tm_year + 1900) << '-';
            ss << std::setfill('0') << std::setw(2) << (timeNow.tm_mon + 1) << '-';
            ss << std::setfill('0') << std::setw(2) << timeNow.tm_mday << 'T';
            ss << std::setfill('0') << std::setw(2) << timeNow.tm_hour << ':';
            ss << std::setfill('0') << std::setw(2) << timeNow.tm_min << ':';
            ss << std::setfill('0') << std::setw(2) << timeNow.tm_sec << '.';
            ss << std::setfill('0') << std::setw(3) << unsigned(millis % 1000) << 'Z';
            ss << "|";

            ss << std::setfill('0') << std::setw(8) << gettid();
            ss << "|";
            ss << levels[level];
            ss << "|";
            ss << component;
            ss << "|";
            ss << fmt;

            va_list ap;
            va_start(ap, fmt);
            int len = vsnprintf(buffer, sizeof(buffer) - 1, ss.str().c_str(), ap);
            // Avoid stack corruption if vsnprintf failed to format the output
            // and returned -1
            if ((len > 0) && (len < DBG_BUFFER_LEN))
            {
                // Make sure all of our debug strings contain EOL
                buffer[len] = '\n';
                // Log to debug log file if enabled
                if (debugLogStream && debugLogStream->good())
                {
                    (*debugLogStream) << buffer;
                    // flush is not very efficient, but needed to get realtime file updates
                    debugLogStream->flush();
                }
            }
            va_end(ap);
#endif
#else       /* Avoid unused parameter warning */
            (void)(level);
            (void)(component);
            (void)(fmt);
#endif /* of #ifdef HAVE_MAT_LOGGING */
        }

    } // namespace detail

    std::shared_ptr<ITaskDispatcher> PlatformAbstractionLayer::getDefaultTaskDispatcher()
    {
        std::lock_guard<std::mutex> lock(m_stateLock);
        if (!m_taskDispatcher)
        {
            // Default implementation of task dispatcher is a single-threaded worker thread task queue
            LOG_TRACE("Initializing PAL worker thread");
            m_taskDispatcher = PAL::WorkerThreadFactory::Create();
        }
        return m_taskDispatcher;
    }

    std::string PlatformAbstractionLayer::generateUuidString() const
    {
#ifdef _WIN32
        GUID uuid = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };
        const HRESULT hr = CoCreateGuid(&uuid);
        if (FAILED(hr))
        {
            LOG_ERROR("CoCreateGuid failed: 0x%08lx", static_cast<unsigned long>(hr));
            return {};
        }
        return MAT::to_string(uuid);
#elif defined(__APPLE__)
        auto uuid {CFUUIDCreate(kCFAllocatorDefault)};
        if(!uuid)
        {
            return {};
        }
        auto uuidStrRef {CFUUIDCreateString(kCFAllocatorDefault, uuid)};
        CFRelease(uuid);
        if(!uuidStrRef)
        {
            return {};
        }
        std::string uuidStr;
        if(CFStringGetCStringPtr(uuidStrRef, kCFStringEncodingASCII))
        {
            uuidStr = CFStringGetCStringPtr(uuidStrRef, kCFStringEncodingASCII);
        }
        else
        {
            const auto uuidNullTerminatedSize {CFStringGetLength(uuidStrRef) + 1};
            uuidStr.resize(uuidNullTerminatedSize);
            CFStringGetCString(uuidStrRef, &uuidStr[0], uuidNullTerminatedSize, kCFStringEncodingASCII);
        }
        CFRelease(uuidStrRef);
	std::transform(uuidStr.begin(), uuidStr.end(), uuidStr.begin(), ::tolower);
        return uuidStr;
#else
        // Use std::random_device -- a non-deterministic, CSPRNG-backed source on
        // the platforms we target (glibc/bionic/libc++ draw from getrandom or
        // /dev/urandom) -- instead of std::rand()/srand(time(0)), so the session
        // and event identifiers built from it are not predictable. It is
        // thread_local so the backing source is opened once per thread rather than
        // on every call (generateUuidString is on the event logging hot path), and
        // the 128 bits are drawn with four operator() calls instead of eleven
        // (random_device::max() is guaranteed to span the full unsigned int range).
        thread_local std::random_device rd;

        GUID_t uuid;
        const uint32_t r0 = rd();
        const uint32_t r1 = rd();
        const uint32_t r2 = rd();
        const uint32_t r3 = rd();
        uuid.Data1 = r0;
        uuid.Data2 = static_cast<uint16_t>(r1);
        uuid.Data3 = static_cast<uint16_t>(r1 >> 16);
        uuid.Data4[0] = static_cast<uint8_t>(r2);
        uuid.Data4[1] = static_cast<uint8_t>(r2 >> 8);
        uuid.Data4[2] = static_cast<uint8_t>(r2 >> 16);
        uuid.Data4[3] = static_cast<uint8_t>(r2 >> 24);
        uuid.Data4[4] = static_cast<uint8_t>(r3);
        uuid.Data4[5] = static_cast<uint8_t>(r3 >> 8);
        uuid.Data4[6] = static_cast<uint8_t>(r3 >> 16);
        uuid.Data4[7] = static_cast<uint8_t>(r3 >> 24);

        // TODO: [MG] - replace this sprintf by more robust GUID to string converter
        char buf[40] = { 0 };
        sprintf(buf,
            "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            uuid.Data1, uuid.Data2, uuid.Data3,
            uuid.Data4[0], uuid.Data4[1], uuid.Data4[2], uuid.Data4[3],
            uuid.Data4[4], uuid.Data4[5], uuid.Data4[6], uuid.Data4[7]);
        return buf;
#endif
    }

    int64_t PlatformAbstractionLayer::getUtcSystemTimeMs() const
    {
#ifdef _WIN32
        FILETIME fileTime;
        getSystemTimeAsFileTime(fileTime);
        ULARGE_INTEGER now;
        now.LowPart = fileTime.dwLowDateTime;
        now.HighPart = fileTime.dwHighDateTime;
        return (now.QuadPart - 116444736000000000ull) / 10000;
#else
        return std::chrono::system_clock::now().time_since_epoch() / std::chrono::milliseconds(1);
#endif
    }

    int64_t PlatformAbstractionLayer::getUtcSystemTime() const
    {
        return getUtcSystemTimeMs() / 1000;
    }

    int64_t PlatformAbstractionLayer::getUtcSystemTimeinTicks() const
    {
#ifdef _WIN32
        FILETIME tocks;
        getSystemTimeAsFileTime(tocks);
        ULONGLONG ticks = (ULONGLONG(tocks.dwHighDateTime) << 32) | tocks.dwLowDateTime;
        // number of days from beginning to 1601 multiplied by ticks per day
        return ticks + 0x701ce1722770000ULL;
#else
        // On Un*x systems system_clock de-facto contains UTC time. Ref:
        // https://en.cppreference.com/w/cpp/chrono/system_clock
        // This UTC epoch contract has been signed in blood since C++20
        std::chrono::time_point<std::chrono::system_clock> now = std::chrono::system_clock::now();
        auto duration = now.time_since_epoch();
        auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
        int64_t ticks = nanos / 100; // convert nanoseconds to .NET ticks (1 tick = 100ns)
        ticks += static_cast<int64_t>(0x89F7FF5F7B58000ULL); // UTC time 0 in .NET ticks
        return ticks;
#endif
    }

    std::string PlatformAbstractionLayer::formatUtcTimestampMsAsISO8601(int64_t timestampMs) const
    {
#ifdef _WIN32
        __time64_t seconds = static_cast<__time64_t>(timestampMs / 1000);
        tm timeParts;
        if (::_gmtime64_s(&timeParts, &seconds) != 0)
        {
            return {};
        }
#else
        time_t seconds = static_cast<time_t>(timestampMs / 1000);
        tm timeParts;
        if (gmtime_r(&seconds, &timeParts) == nullptr)
        {
            return {};
        }
#endif

        const int milliseconds = static_cast<int>(timestampMs % 1000);
        char buf[128] = { 0 };
        const int length = snprintf(
            buf,
            sizeof(buf),
            "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
            1900 + timeParts.tm_year,
            1 + timeParts.tm_mon,
            timeParts.tm_mday,
            timeParts.tm_hour,
            timeParts.tm_min,
            timeParts.tm_sec,
            milliseconds);
        if (length < 0 || static_cast<size_t>(length) >= sizeof(buf))
        {
            LOG_ERROR("Failed to format UTC timestamp");
            return {};
        }
        return std::string(buf, static_cast<size_t>(length));
    }

    /**
     * Get monotonic time in milliseconds.
     *
     * PAL function used by the following comonents:
     * - HttpClientManager request perf counter
     * - PAL WorkItem scheduler
     * - SQLiteWrapper perf counter
     */
    uint64_t PlatformAbstractionLayer::getMonotonicTimeMs() const
    {
#ifdef USE_WIN32_PERFCOUNTER
        /* Win32 API implementation */
        static std::once_flag frequencyOnce;
        static int64_t frequency = 0;
        std::call_once(frequencyOnce, [] {
            LARGE_INTEGER ticksInOneSecond;
            if (::QueryPerformanceFrequency(&ticksInOneSecond))
            {
                frequency = ticksInOneSecond.QuadPart;
            }
        });

        LARGE_INTEGER now;
        ::QueryPerformanceCounter(&now);
        if (frequency <= 0)
        {
            return std::chrono::steady_clock::now().time_since_epoch() / std::chrono::milliseconds(1);
        }

        const int64_t wholeSeconds = now.QuadPart / frequency;
        const int64_t remainder = now.QuadPart % frequency;
        return static_cast<uint64_t>(wholeSeconds) * 1000u +
            static_cast<uint64_t>((remainder * 1000) / frequency);
#else
        /* Cross-platform C++11 implementation */
        return std::chrono::steady_clock::now().time_since_epoch() / std::chrono::milliseconds(1);
#endif
    }

    void PlatformAbstractionLayer::registerSemanticContext(ISemanticContext* context)
    {
        std::shared_ptr<IDeviceInformation> deviceInformation;
        std::shared_ptr<ISystemInformation> systemInformation;
        std::shared_ptr<INetworkInformation> networkInformation;
        {
            std::lock_guard<std::mutex> lock(m_stateLock);
            deviceInformation = m_DeviceInformation;
            systemInformation = m_SystemInformation;
            networkInformation = m_NetworkInformation;
        }

        if (deviceInformation != nullptr)
        {
            const auto& deviceId = deviceInformation->GetDeviceId();
#ifdef MATSDK_DISABLE_DEVICE_ID
            if (!deviceId.empty())
#endif
                context->SetDeviceId(deviceId);
            context->SetDeviceModel(deviceInformation->GetModel());
            context->SetDeviceMake(deviceInformation->GetManufacturer());
        }

        if (systemInformation != nullptr)
        {
            // Get SystemInfo common fields
            context->SetOsVersion(systemInformation->GetOsMajorVersion());
            context->SetOsName(systemInformation->GetOsName());
            context->SetOsBuild(systemInformation->GetOsFullVersion());
            context->SetDeviceClass(systemInformation->GetDeviceClass());

            // AppInfo fields
            context->SetAppId(systemInformation->GetAppId());
            context->SetAppVersion(systemInformation->GetAppVersion());
            context->SetAppLanguage(systemInformation->GetAppLanguage());

            // UserInfo fields.
            context->SetUserLanguage(systemInformation->GetUserLanguage());
            context->SetUserTimeZone(systemInformation->GetUserTimeZone());
            //context->SetUserAdvertisingId(systemInformation->GetUserAdvertisingId());

            context->SetCommercialId(systemInformation->GetCommercialId());
        }
        if (networkInformation != nullptr)
        {
            // Get NetworkInfo common fields
            context->SetNetworkProvider(networkInformation->GetNetworkProvider());
            context->SetNetworkCost(networkInformation->GetNetworkCost());
            context->SetNetworkType(networkInformation->GetNetworkType());
        }
    }

#undef OS_NAME
#if defined(_WIN32)
    #define OS_NAME     "Windows"
#elif defined(__APPLE__)
    #include "TargetConditionals.h"
    #if TARGET_IPHONE_SIMULATOR
        #define OS_NAME    "iOSSim"
    #elif TARGET_OS_IPHONE
        #define OS_NAME    "iOS"
    #elif TARGET_OS_MAC
        #define OS_NAME    "MacOSX"
    #else
        #define OS_NAME    "UnknownApple"
    #endif
#elif defined(ANDROID) || defined(__ANDROID__)
    #define OS_NAME "Android"
#elif defined(__linux__) || defined(LINUX) || defined(linux)
    #define OS_NAME     "Linux"
#else
    #define OS_NAME     "Unknown"
#endif

    const std::string& PlatformAbstractionLayer::getSdkVersion() const
    {
        // Like GetPAL(), this immutable value must survive late upload workers.
        using SdkVersion = std::string;
        alignas(SdkVersion) static unsigned char storage[sizeof(SdkVersion)];
        static const SdkVersion* sdkVersion = ::new (storage)
            SdkVersion(EVTSDK_VERSION_PREFIX "-" OS_NAME "-C++-" ECS_SUPP "-" BUILD_VERSION_STR);
        return *sdkVersion;
    }

    void PlatformAbstractionLayer::initialize(IRuntimeConfig& configuration)
    {
        {
            std::unique_lock<std::mutex> lock(m_stateLock);
            m_stateChanged.wait(lock, [this] { return !m_initializing; });
            if (m_palStarted > 0)
            {
                const size_t count = ++m_palStarted;
                lock.unlock();
                LOG_INFO("Already initialized: %zu", count);
                (void)count;
                return;
            }
            m_initializing = true;
        }

        // Platform provider factories can invoke callbacks that access PAL.
        uint64_t logEpoch = 0;
        std::shared_ptr<ISystemInformation> systemInformation;
        std::shared_ptr<IDeviceInformation> deviceInformation;
        std::shared_ptr<INetworkInformation> networkInformation;
#if HAVE_EXCEPTIONS
        try
        {
#endif
            std::string traceFolderPath = MAT::GetTempDirectory();
            if (configuration.HasConfig(CFG_STR_TRACE_FOLDER_PATH))
            {
                traceFolderPath = static_cast<std::string&>(configuration[CFG_STR_TRACE_FOLDER_PATH]);
            }

            detail::log_init(configuration[CFG_BOOL_ENABLE_TRACE], traceFolderPath, logEpoch);
            LOG_TRACE("Initializing...");
            systemInformation = SystemInformationImpl::Create(configuration);
            deviceInformation = DeviceInformationImpl::Create(configuration);
            networkInformation = NetworkInformationImpl::Create(configuration);
#if HAVE_EXCEPTIONS
        }
        catch (...)
        {
            networkInformation.reset();
            deviceInformation.reset();
            systemInformation.reset();
            detail::log_done(logEpoch);
            {
                std::lock_guard<std::mutex> lock(m_stateLock);
                m_initializing = false;
            }
            m_stateChanged.notify_all();
            throw;
        }
#endif

        {
            std::lock_guard<std::mutex> lock(m_stateLock);
            m_SystemInformation = std::move(systemInformation);
            m_DeviceInformation = std::move(deviceInformation);
            m_NetworkInformation = std::move(networkInformation);
            m_logEpoch = logEpoch;
            m_palStarted = 1;
            m_initializing = false;
        }
        m_stateChanged.notify_all();
        LOG_INFO("Initialized");
    }

    std::shared_ptr<INetworkInformation> PlatformAbstractionLayer::GetNetworkInformation() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_stateLock);
        return m_NetworkInformation;
    }

    std::shared_ptr<IDeviceInformation> PlatformAbstractionLayer::GetDeviceInformation() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_stateLock);
        return m_DeviceInformation;
    }

    std::shared_ptr<ISystemInformation> PlatformAbstractionLayer::GetSystemInformation() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_stateLock);
        return m_SystemInformation;
    }

    void PlatformAbstractionLayer::shutdown()
    {
        std::shared_ptr<ITaskDispatcher> taskDispatcher;
        std::shared_ptr<ISystemInformation> systemInformation;
        std::shared_ptr<IDeviceInformation> deviceInformation;
        std::shared_ptr<INetworkInformation> networkInformation;
        uint64_t logEpoch = 0;
        {
            std::unique_lock<std::mutex> lock(m_stateLock);
            m_stateChanged.wait(lock, [this] { return !m_initializing; });
            if (m_palStarted == 0)
            {
                lock.unlock();
                LOG_ERROR("PAL is already shutdown!");
                return;
            }
            if (--m_palStarted > 0)
            {
                const size_t count = m_palStarted;
                lock.unlock();
                LOG_INFO("Shutting down: %zu", count);
                (void)count;
                return;
            }

            taskDispatcher = std::move(m_taskDispatcher);
            systemInformation = std::move(m_SystemInformation);
            deviceInformation = std::move(m_DeviceInformation);
            networkInformation = std::move(m_NetworkInformation);
            logEpoch = m_logEpoch;
            m_logEpoch = 0;
        }

        LOG_TRACE("Shutting down...");
        // Releasing the last dispatcher reference can join a worker that re-enters PAL.
        taskDispatcher.reset();
        systemInformation.reset();
        deviceInformation.reset();
        networkInformation.reset();
        LOG_INFO("Shut down");
        detail::log_done(logEpoch);
    }

#ifndef HAVE_MAT_UTC
    bool PlatformAbstractionLayer::IsUtcRegistrationEnabledinWindows() const noexcept
    {
        return false;
    }

    bool PlatformAbstractionLayer::RegisterIkeyWithWindowsTelemetry(std::string const&, int, int)
    {
        return false;
    }
#endif

} PAL_NS_END
