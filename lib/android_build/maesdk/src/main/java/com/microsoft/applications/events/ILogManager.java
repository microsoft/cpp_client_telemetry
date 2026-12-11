//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
package com.microsoft.applications.events;

import java.util.Date;
import java.util.UUID;

/**
 * An instance telemetry manager.
 *
 * <p>Coordinate shutdown with application callers. Finish logging calls before teardown.
 * Cleanup remains possible until close; stop using loggers, contexts and native pointers
 * before the final close. Do not close or tear down a manager from one of its callbacks.
 */
public interface ILogManager extends AutoCloseable {

  public ILogger getLogger(String token, String source, String scope);

  public ILogConfiguration getLogConfigurationCopy();

  /**
   * Closes this manager handle.
   *
   * @throws IllegalStateException if native cleanup or release fails
   */
  @Override
  public void close() throws Exception;

  /**
   * Tears down the telemetry pipeline and releases this handle's registered data viewers.
   *
   * <p>Teardown stops the pipeline for all handles sharing this manager. For named exclusive
   * managers from {@link LogManagerProvider}, the last explicit {@code close()} after teardown
   * releases the native manager. Teardown itself keeps handles available for cleanup.
   *
   * @throws IllegalStateException if native teardown fails
   */
  public void flushAndTeardown();

  public Status flush();

  public Status uploadNow();

  public Status pauseTransmission();

  public Status resumeTransmission();

  public Status setTicketToken(TicketType type, final String tokenValue);

  public Status setTransmitProfile(TransmitProfile profile);

  public Status setTransmitProfile(String profile);

  public Status loadTransmitProfiles(String profilesJson);

  public Status resetTransmitProfiles();

  public String getTransmitProfileName();

  public ISemanticContext getSemanticContext();

  public Status setContext(final String name, final String value, final PiiKind piiKind);

  public Status setContext(final String name, final int value, final PiiKind piiKind);

  public Status setContext(final String name, final long value, final PiiKind piiKind);

  public Status setContext(final String name, final double value, final PiiKind piiKind);

  public Status setContext(final String name, final boolean value, final PiiKind piiKind);

  public Status setContext(final String name, final Date value, final PiiKind piiKind);

  public Status setContext(final String name, final UUID value, final PiiKind piiKind);

  public boolean initializeDiagnosticDataViewer(String machineIdentifier, String endpoint);

  public void disableViewer();

  public boolean isViewerEnabled();

  public String getCurrentEndpoint();

  /**
   * Registers a caller-provided data viewer with this LogManager.
   *
   * <p>This is an optional capability. The default implementation returns {@code false} so that
   * existing implementations of this interface remain source compatible; implementations that
   * support data viewers override it.
   *
   * @return {@code true} when the viewer was registered, {@code false} for invalid input, a
   *     duplicate viewer name, or when the implementation does not support data viewers
   */
  default boolean registerDataViewer(IDataViewer dataViewer) {
    return false;
  }

  /**
   * Unregisters a caller-provided data viewer by its unique name.
   *
   * <p>This is an optional capability. The default implementation returns {@code false} so that
   * existing implementations of this interface remain source compatible; implementations that
   * support data viewers override it.
   *
   * <p>Does not wait for a callback already in progress; see {@link IDataViewer}.
   *
   * @return {@code true} when the viewer was unregistered, {@code false} when it was not
   *     registered, or when the implementation does not support data viewers
   */
  default boolean unregisterDataViewer(String viewerName) {
    return false;
  }

  public LogSessionData getLogSessionData();

  public void setLevelFilter(int defaultLevel, int[] allowedLevels);

  public void addEventListener(DebugEventType eventType, DebugEventListener listener);

  public void removeEventListener(DebugEventType eventType, DebugEventListener listener);

  public boolean registerPrivacyGuard();

  public boolean unregisterPrivacyGuard();

  public boolean registerSignals();

  public boolean unregisterSignals();

  public boolean registerSanitizer();

  public boolean unregisterSanitizer();

  public void pauseActivity();
  public void resumeActivity();
  public void waitPause();
  public boolean startActivity();
  public void endActivity();
}
