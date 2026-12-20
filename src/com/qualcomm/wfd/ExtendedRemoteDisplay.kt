/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.qualcomm.wfd

import android.content.Context
import android.media.RemoteDisplay
import android.os.Handler
import android.view.Surface
import dalvik.system.CloseGuard

/** In-process WFD source, loaded by ExtendedRemoteDisplayHelper from WfdCommon.jar. */
class ExtendedRemoteDisplay
private constructor(
    private val listener: RemoteDisplay.Listener,
    private val handler: Handler,
    private val opPackageName: String,
) {
    private val guard = CloseGuard.get()

    private var ptr = 0L

    private external fun nativeListen(iface: String, opPackageName: String): Long

    private external fun nativeDispose(ptr: Long)

    private external fun nativePause(ptr: Long)

    private external fun nativeResume(ptr: Long)

    protected fun finalize() {
        dispose(true)
    }

    fun dispose() {
        dispose(false)
    }

    fun pause() {
        nativePause(ptr)
    }

    fun resume() {
        nativeResume(ptr)
    }

    @Synchronized
    private fun dispose(finalized: Boolean) {
        if (ptr != 0L) {
            if (finalized) {
                guard.warnIfOpen()
            } else {
                guard.close()
            }

            nativeDispose(ptr)
            ptr = 0L
        }
    }

    private fun startListening(iface: String) {
        ptr = nativeListen(iface, opPackageName)
        check(ptr != 0L) { "Could not start listening for remote display connection on \"$iface\"" }
        guard.open("dispose")
    }

    // Called from native.
    private fun notifyDisplayConnected(
        surface: Surface,
        width: Int,
        height: Int,
        flags: Int,
        session: Int,
    ) {
        handler.post { listener.onDisplayConnected(surface, width, height, flags, session) }
    }

    // Called from native.
    private fun notifyDisplayDisconnected() {
        handler.post { listener.onDisplayDisconnected() }
    }

    // Called from native.
    private fun notifyDisplayError(error: Int) {
        handler.post { listener.onDisplayError(error) }
    }

    companion object {
        init {
            System.loadLibrary("wfd_jni")
        }

        @JvmStatic
        fun listen(
            iface: String?,
            listener: RemoteDisplay.Listener?,
            handler: Handler?,
            context: Context,
        ): ExtendedRemoteDisplay {
            requireNotNull(iface) { "iface must not be null" }
            requireNotNull(listener) { "listener must not be null" }
            requireNotNull(handler) { "handler must not be null" }

            return ExtendedRemoteDisplay(listener, handler, context.opPackageName).apply {
                startListening(iface)
            }
        }
    }
}
