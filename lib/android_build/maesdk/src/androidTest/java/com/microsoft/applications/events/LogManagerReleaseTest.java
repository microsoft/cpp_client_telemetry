//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
package com.microsoft.applications.events;

import android.content.Context;
import android.os.Debug;
import android.util.Log;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;

import org.junit.BeforeClass;
import org.junit.Test;
import org.junit.runner.RunWith;

import java.io.File;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.UUID;
import java.util.concurrent.atomic.AtomicInteger;

import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class LogManagerReleaseTest {
  private static final String TOKEN =
      "0123456789abcdef0123456789abcdef-01234567-0123-0123-0123-0123456789ab-0123";
  private static Context context;

  @BeforeClass
  public static void initializeSdk() {
    System.loadLibrary("maesdk");
    context = InstrumentationRegistry.getInstrumentation().getTargetContext();
    new HttpClient(context, (parent, url, method, body, requestId, headers) ->
        () -> parent.dispatchCallback(requestId, 200, new String[0], new byte[0]));
    OfflineRoom.connectContext(context);
  }

  private static ILogConfiguration configuration(String name, String host) {
    ILogConfiguration config = LogManager.logConfigurationFactory();
    config.set(LogConfigurationKey.CFG_STR_PRIMARY_TOKEN, TOKEN);
    if (name != null) {
      config.set(LogConfigurationKey.CFG_STR_FACTORY_NAME, name);
    }
    if (host != null) {
      ILogConfiguration factory = LogManager.logConfigurationFactory();
      factory.set(LogConfigurationKey.CFG_STR_FACTORY_HOST, host);
      config.set(LogConfigurationKey.CFG_MAP_FACTORY_CONFIG, factory);
    }
    config.set(LogConfigurationKey.CFG_STR_COLLECTOR_URL, "https://release.example.invalid/");
    config.set(LogConfigurationKey.CFG_STR_CACHE_FILE_PATH,
        new File(context.getCacheDir(),
            name == null || name.isEmpty() ? "default-release-test" : name).getPath());
    // Paused transmission and no teardown upload isolate factory release from HTTP cancellation.
    config.set(LogConfigurationKey.CFG_INT_MAX_TEARDOWN_TIME, 0L);
    return config;
  }

  private static long assertUsable(ILogManager manager) throws Exception {
    AtomicInteger logged = new AtomicInteger();
    DebugEventListener listener = new DebugEventListener() {
      @Override
      public void onDebugEvent(DebugEvent event) {
        logged.incrementAndGet();
      }
    };
    manager.addEventListener(DebugEventType.EVT_LOG_EVENT, listener);
    try (ILogger logger = manager.getLogger(TOKEN, "release-test", "")) {
      assertNotEquals(0L, logger.getNativeILoggerPtr());
      logger.setContext("ReleaseTest", "active");
      logger.logEvent("ReleaseTest");
      assertEquals(1, logged.get());
      return logger.getNativeILoggerPtr();
    } finally {
      manager.removeEventListener(DebugEventType.EVT_LOG_EVENT, listener);
    }
  }

  @Test
  public void sameIdentityCanBeRecreatedAfterTeardownAndClose() throws Exception {
    for (String host : new String[] {null, ""}) {
      String name = "release-" + UUID.randomUUID();
      long previousLogger = 0;
      for (int cycle = 0; cycle < 3; ++cycle) {
        ILogManager manager =
            LogManagerProvider.createLogManager(configuration(name, host));
        DebugEventListener listener = new DebugEventListener() {
          @Override
          public void onDebugEvent(DebugEvent event) {}
        };
        try {
          manager.addEventListener(DebugEventType.EVT_LOG_EVENT, listener);
          assertNotEquals(-1L, listener.nativeIdentity);
          manager.pauseTransmission();
          long logger = assertUsable(manager);
          // Default native teardown retains dead loggers, so recreation must return a fresh one.
          assertNotEquals(previousLogger, logger);
          previousLogger = logger;
          manager.flushAndTeardown();
          manager.flushAndTeardown();
          manager.getSemanticContext().setAppId("after-teardown");
          manager.removeEventListener(DebugEventType.EVT_LOG_EVENT, listener);
          assertEquals(-1L, listener.nativeIdentity);
          manager.close();
          manager.close();
          assertThrows(NullPointerException.class, () -> manager.getSemanticContext());
          try (ILogManager recreated =
              LogManagerProvider.createLogManager(configuration(name, host))) {
            recreated.pauseTransmission();
            long recreatedLogger = assertUsable(recreated);
            assertNotEquals(logger, recreatedLogger);
            manager.close();
            manager.close();
            assertEquals(recreatedLogger, assertUsable(recreated));
            recreated.flushAndTeardown();
          }
        } finally {
          manager.removeEventListener(DebugEventType.EVT_LOG_EVENT, listener);
          manager.close();
          manager.close();
        }
      }
    }
  }

  @Test
  public void closeWithoutTeardownKeepsCachedManager() throws Exception {
    for (String host : new String[] {null, ""}) {
      String name = "close-" + UUID.randomUUID();
      ILogManager original =
          LogManagerProvider.createLogManager(configuration(name, host));
      original.pauseTransmission();
      long originalLogger = assertUsable(original);
      original.close();
      original.close();
      try (ILogManager reopened =
          LogManagerProvider.createLogManager(configuration(name, host))) {
        assertEquals(originalLogger, assertUsable(reopened));
        reopened.flushAndTeardown();
      }
    }
  }

  @Test
  public void teardownStopsAliasesAndReleaseWaitsForTheirClose() throws Exception {
    for (boolean closeOriginalFirst : new boolean[] {true, false}) {
      String name = "alias-" + UUID.randomUUID();
      ILogManager original = LogManagerProvider.createLogManager(
          configuration(name, null));
      original.pauseTransmission();
      ILogManager alias = LogManagerProvider.createLogManager(
          configuration(name, ""));
      ILogManager first = closeOriginalFirst ? original : alias;
      ILogManager survivor = closeOriginalFirst ? alias : original;
      long originalLogger = assertUsable(original);
      try {
        first.close();
        first.close();
        assertEquals(originalLogger, assertUsable(survivor));
        ILogManager otherAlias = LogManagerProvider.createLogManager(
            configuration(name, null));
        try {
          survivor.flushAndTeardown();
          survivor.getSemanticContext().setAppId("survivor-after-teardown");
          assertThrows(NullPointerException.class,
              () -> otherAlias.getLogger(TOKEN, "release-test", ""));
          otherAlias.getSemanticContext().setAppId("alias-after-teardown");
          try (ILogManager lateAlias =
              LogManagerProvider.createLogManager(configuration(name, null))) {
            assertThrows(NullPointerException.class,
                () -> lateAlias.getLogger(TOKEN, "release-test", ""));
            survivor.close();
            otherAlias.close();
            lateAlias.getSemanticContext().setAppId("late-alias-after-close");
          }
        } finally {
          otherAlias.close();
        }
      } finally {
        original.close();
        alias.close();
      }
      try (ILogManager recreated = LogManagerProvider.createLogManager(
          configuration(name, null))) {
        recreated.pauseTransmission();
        assertNotEquals(originalLogger, assertUsable(recreated));
        recreated.flushAndTeardown();
      }
    }
  }

  private static void logStressResources(
      int completedCycles, ArrayList<WeakReference<IDataViewer>> viewers) throws Exception {
    Runtime runtime = Runtime.getRuntime();
    runtime.gc();
    System.runFinalization();
    Thread.sleep(100);
    runtime.gc();
    int retainedViewers = 0;
    for (WeakReference<IDataViewer> viewer : viewers) {
      if (viewer.get() != null) {
        ++retainedViewers;
      }
    }
    Debug.MemoryInfo memory = new Debug.MemoryInfo();
    Debug.getMemoryInfo(memory);
    String[] threads = new File("/proc/self/task").list();
    String[] descriptors = new File("/proc/self/fd").list();
    assertNotNull(threads);
    assertNotNull(descriptors);
    // Configuration records and native dead loggers intentionally persist; report, not cap, memory.
    Log.i("MAE.ReleaseStress", "cycles=" + completedCycles
        + " nativeBytes=" + Debug.getNativeHeapAllocatedSize()
        + " javaBytes=" + (runtime.totalMemory() - runtime.freeMemory())
        + " pssKb=" + memory.getTotalPss()
        + " threads=" + threads.length + " fds=" + descriptors.length
        + " retainedViewers=" + retainedViewers + "/" + viewers.size());
  }

  private void registerStressViewer(
      ILogManager manager, ArrayList<WeakReference<IDataViewer>> viewers) {
    IDataViewer viewer = new IDataViewer() {
      @Override
      public void receiveData(byte[] packetData) {}

      @Override
      public String getName() {
        return "release-stress-viewer";
      }

      @Override
      public boolean isTransmissionEnabled() {
        return true;
      }

      @Override
      public String getCurrentEndpoint() {
        return "";
      }
    };
    viewers.add(new WeakReference<>(viewer));
    assertTrue(manager.registerDataViewer(viewer));
  }

  @Test(timeout = 180000)
  public void repeatedLifecycleAndPauseResumeKeepSameIdentityReusable() throws Exception {
    String name = "stress-" + UUID.randomUUID();
    ArrayList<WeakReference<IDataViewer>> viewers = new ArrayList<>();
    // Alternate sole-owner and aliased generations; 200 is a bounded stress sample, not a limit.
    try (ILogManager control =
        LogManagerProvider.createLogManager(configuration(name + "-control", null))) {
      control.pauseTransmission();
      long controlLogger = assertUsable(control);
      long previousLogger = 0;
      logStressResources(0, viewers);
      for (int cycle = 0; cycle < 200; ++cycle) {
        ILogManager manager = LogManagerProvider.createLogManager(
            configuration(name, cycle % 2 == 0 ? null : ""));
        ILogManager alias = cycle % 2 == 0 ? null
            : LogManagerProvider.createLogManager(configuration(name, null));
        AtomicInteger logged = new AtomicInteger();
        DebugEventListener listener = new DebugEventListener() {
          @Override
          public void onDebugEvent(DebugEvent event) {
            logged.incrementAndGet();
          }
        };
        try {
          assertEquals(Status.SUCCESS, manager.pauseTransmission());
          // Keep the viewer's strong test reference outside the frame used for heap checkpoints.
          registerStressViewer(manager, viewers);
          manager.addEventListener(DebugEventType.EVT_LOG_EVENT, listener);
          try (ILogger logger = manager.getLogger(TOKEN, "release-stress", "")) {
            long nativeLogger = logger.getNativeILoggerPtr();
            assertNotEquals(previousLogger, nativeLogger);
            previousLogger = nativeLogger;
            for (int transition = 0; transition < 3; ++transition) {
              assertEquals(Status.SUCCESS, manager.pauseTransmission());
              assertEquals(Status.SUCCESS, manager.pauseTransmission());
              logger.logEvent("PausedLifecycleEvent");
              assertEquals(Status.SUCCESS, manager.resumeTransmission());
              assertEquals(Status.SUCCESS, manager.resumeTransmission());
              logger.logEvent("ResumedLifecycleEvent");
              assertEquals(nativeLogger, logger.getNativeILoggerPtr());
            }
            assertEquals(6, logged.get());
          }
          assertEquals(Status.SUCCESS, manager.pauseTransmission());
          manager.flushAndTeardown();
          manager.flushAndTeardown();
          assertFalse(manager.unregisterDataViewer("release-stress-viewer"));
          manager.getSemanticContext().setAppId("stress-after-teardown");
          manager.removeEventListener(DebugEventType.EVT_LOG_EVENT, listener);
          assertEquals(-1L, listener.nativeIdentity);
          if (alias != null) {
            try (ILogManager lateAlias =
                LogManagerProvider.createLogManager(configuration(name, ""))) {
              assertThrows(NullPointerException.class,
                  () -> lateAlias.getLogger(TOKEN, "release-stress", ""));
              ILogManager first = cycle % 4 == 1 ? manager : alias;
              ILogManager second = cycle % 4 == 1 ? alias : manager;
              first.close();
              first.close();
              second.getSemanticContext().setAppId("stress-alias-cleanup");
              second.close();
              lateAlias.getSemanticContext().setAppId("stress-late-alias-cleanup");
            }
          }
        } finally {
          manager.removeEventListener(DebugEventType.EVT_LOG_EVENT, listener);
          manager.close();
          manager.close();
          if (alias != null) {
            alias.close();
          }
        }
        try (ILogManager replacement =
            LogManagerProvider.createLogManager(configuration(name, null))) {
          replacement.pauseTransmission();
          manager.close();
          manager.close();
          assertNotEquals(previousLogger, assertUsable(replacement));
          replacement.flushAndTeardown();
        }
        if ((cycle + 1) % 50 == 0) {
          assertEquals(controlLogger, assertUsable(control));
          logStressResources(cycle + 1, viewers);
        }
      }
      control.flushAndTeardown();
    }
  }

  @Test
  public void releaseDoesNotStopDefaultSharedOrStaticManagers() throws Exception {
    String suffix = UUID.randomUUID().toString();
    String sharedName = "shared-" + suffix;
    ILogConfiguration defaults = configuration(null, null);
    ILogConfiguration shared = configuration(sharedName, sharedName);
    ILogManager defaultManager = LogManagerProvider.createLogManager(defaults);
    ILogManager defaultAlias = LogManagerProvider.createLogManager(configuration("", null));
    ILogManager sharedManager = LogManagerProvider.createLogManager(shared);
    ILogManager sharedAlias = LogManagerProvider.createLogManager(shared);
    ILogManager guest = LogManagerProvider.createLogManager(
        configuration("guest-" + suffix, sharedName));
    ILogger staticLogger = LogManager.initialize(TOKEN,
        configuration("static-" + suffix, null));
    try {
      defaultManager.pauseTransmission();
      sharedManager.pauseTransmission();
      LogManager.pauseTransmission();
      try (ILogManager named = LogManagerProvider.createLogManager(
          configuration("named-" + suffix, null))) {
        named.pauseTransmission();
        assertUsable(named);
        named.flushAndTeardown();
      }
      defaultManager.close();
      sharedManager.close();
      assertUsable(defaultAlias);
      assertEquals(assertUsable(sharedAlias), assertUsable(guest));
      assertNotEquals(0L, staticLogger.getNativeILoggerPtr());
      staticLogger.logEvent("StaticSurvivesNamedRelease");
      try (ILogger anotherStaticLogger = LogManager.getLogger(TOKEN, "release-test")) {
        assertNotNull(anotherStaticLogger);
        assertNotEquals(0L, anotherStaticLogger.getNativeILoggerPtr());
      }
    } finally {
      staticLogger.close();
      guest.flushAndTeardown();
      defaultManager.close();
      defaultAlias.close();
      sharedManager.close();
      sharedAlias.close();
      guest.close();
      LogManager.flushAndTeardown();
    }
    try (ILogManager reopenedDefault =
        LogManagerProvider.createLogManager(configuration(null, null))) {
      assertUsable(reopenedDefault);
    }
  }
}
