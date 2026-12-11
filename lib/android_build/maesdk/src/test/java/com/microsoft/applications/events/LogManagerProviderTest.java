//
// Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
package com.microsoft.applications.events;

import org.junit.Test;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertThrows;

public class LogManagerProviderTest {
  private static final long OPEN_HANDLE = 17L;

  private static class StatusLogManager extends LogManagerProvider.LogManagerImpl {
    int closeStatus = Status.StatusValues.VALUE_EFAIL;

    StatusLogManager() {
      super(OPEN_HANDLE);
    }

    @Override
    protected int nativeClose(long nativeLogManager) {
      return closeStatus;
    }

    @Override
    protected int nativeFlushAndTeardown(long nativeLogManager) {
      return Status.StatusValues.VALUE_EFAIL;
    }
  }

  @Test
  public void failedClosePreservesHandleForSuccessfulRetry() {
    StatusLogManager manager = new StatusLogManager();

    assertThrows(IllegalStateException.class, () -> manager.close());
    assertEquals(OPEN_HANDLE, manager.nativeLogManager);

    manager.closeStatus = Status.StatusValues.VALUE_SUCCESS;
    manager.close();

    assertEquals(-1L, manager.nativeLogManager);
  }

  @Test
  public void failedTeardownThrowsWithoutRetiringHandle() {
    StatusLogManager manager = new StatusLogManager();

    assertThrows(IllegalStateException.class, () -> manager.flushAndTeardown());

    assertEquals(OPEN_HANDLE, manager.nativeLogManager);
  }
}
