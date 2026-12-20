/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.qualcomm.wfd

import android.content.Context
import android.graphics.Point
import android.hardware.display.DisplayManager
import android.hardware.input.InputManager
import android.media.RemoteDisplay
import android.os.Handler
import android.os.SystemClock
import android.util.Log
import android.util.SparseArray
import android.view.Display
import android.view.InputDevice
import android.view.InputEvent
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import dalvik.system.CloseGuard

/** In-process WFD source, loaded by ExtendedRemoteDisplayHelper from WfdCommon.jar. */
class ExtendedRemoteDisplay
private constructor(
    private val listener: RemoteDisplay.Listener,
    private val handler: Handler,
    context: Context,
) {
    private val guard = CloseGuard.get()
    private val opPackageName = context.opPackageName
    private val displayManager = context.getSystemService(DisplayManager::class.java)!!
    private val inputManager = context.getSystemService(InputManager::class.java)!!

    private var ptr = 0L

    // Negotiated video size, UIBC coordinates are relative to it
    @Volatile private var videoWidth = 0
    @Volatile private var videoHeight = 0

    // UIBC state, only accessed from the native UIBC thread
    private val pointers = SparseArray<MotionEvent.PointerCoords>()
    private var touchDownTime = 0L
    private val keyCharacterMap = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD)

    private external fun nativeListen(iface: String, opPackageName: String, r2: Boolean): Long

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

    private fun startListening(iface: String, r2: Boolean) {
        ptr = nativeListen(iface, opPackageName, r2)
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
        videoWidth = width
        videoHeight = height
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

    // Called from native.
    private fun notifyUibcTouchEvent(type: Int, ids: IntArray, xs: IntArray, ys: IntArray) {
        val now = SystemClock.uptimeMillis()

        for (i in ids.indices) {
            val id = ids[i]
            val existing = pointers.get(id)
            if (existing == null && type != UIBC_TOUCH_DOWN) {
                continue
            }

            val coords =
                existing
                    ?: MotionEvent.PointerCoords().apply {
                        pressure = 1.0f
                        size = 1.0f
                    }

            if (!mapToDisplay(xs[i], ys[i], coords)) {
                return
            }

            when (type) {
                UIBC_TOUCH_DOWN -> {
                    if (existing != null) {
                        continue
                    }
                    pointers.put(id, coords)
                    if (pointers.size() == 1) {
                        touchDownTime = now
                        injectTouch(now, MotionEvent.ACTION_DOWN)
                    } else {
                        injectTouch(
                            now,
                            MotionEvent.ACTION_POINTER_DOWN or
                                (pointers.indexOfKey(id) shl
                                    MotionEvent.ACTION_POINTER_INDEX_SHIFT),
                        )
                    }
                }
                UIBC_TOUCH_UP -> {
                    if (pointers.size() == 1) {
                        injectTouch(now, MotionEvent.ACTION_UP)
                    } else {
                        injectTouch(
                            now,
                            MotionEvent.ACTION_POINTER_UP or
                                (pointers.indexOfKey(id) shl
                                    MotionEvent.ACTION_POINTER_INDEX_SHIFT),
                        )
                    }
                    pointers.remove(id)
                }
            }
        }

        if (type == UIBC_TOUCH_MOVE && pointers.size() > 0) {
            injectTouch(now, MotionEvent.ACTION_MOVE)
        }
    }

    // Called from native.
    private fun notifyUibcKeyEvent(type: Int, keyCode1: Int, keyCode2: Int) {
        // Generic key codes are UTF-16 characters, keyCode2 is only set
        // for characters not representable by a single code unit.
        val keyCode = getSpecialKeyCode(keyCode1)
        val now = SystemClock.uptimeMillis()

        if (keyCode != KeyEvent.KEYCODE_UNKNOWN) {
            injectEvent(
                KeyEvent(
                    now,
                    now,
                    if (type == UIBC_KEY_DOWN) KeyEvent.ACTION_DOWN else KeyEvent.ACTION_UP,
                    keyCode,
                    0,
                    0,
                    KeyCharacterMap.VIRTUAL_KEYBOARD,
                    0,
                    0,
                    InputDevice.SOURCE_KEYBOARD,
                )
            )
            return
        }

        // Inject printable characters as a whole on key down
        if (type != UIBC_KEY_DOWN) {
            return
        }

        val chars =
            if (keyCode2 != 0) {
                charArrayOf(keyCode1.toChar(), keyCode2.toChar())
            } else {
                charArrayOf(keyCode1.toChar())
            }
        val events = keyCharacterMap.getEvents(chars)
        if (events == null) {
            Log.w(TAG, "Can't map UIBC key code $keyCode1")
            return
        }

        for (event in events) {
            injectEvent(KeyEvent.changeTimeRepeat(event, now, 0))
        }
    }

    // Called from native.
    private fun notifyUibcScrollEvent(type: Int, amount: Int) {
        if (pointers.size() > 0) {
            // Don't interfere with an ongoing touch gesture
            return
        }

        val properties =
            MotionEvent.PointerProperties().apply { toolType = MotionEvent.TOOL_TYPE_MOUSE }

        val coords = MotionEvent.PointerCoords()
        if (!mapToDisplay(videoWidth / 2, videoHeight / 2, coords)) {
            return
        }
        // Positive amount is down/right, Android uses negative VSCROLL for down
        if (type == UIBC_VSCROLL) {
            coords.setAxisValue(MotionEvent.AXIS_VSCROLL, -amount.toFloat())
        } else {
            coords.setAxisValue(MotionEvent.AXIS_HSCROLL, amount.toFloat())
        }

        val now = SystemClock.uptimeMillis()
        injectEvent(
            MotionEvent.obtain(
                now,
                now,
                MotionEvent.ACTION_SCROLL,
                1,
                arrayOf(properties),
                arrayOf(coords),
                0,
                0,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_MOUSE,
                0,
            )
        )
    }

    // Maps negotiated video coordinates to the mirrored default display,
    // which is scaled to fit the video frame and centered.
    private fun mapToDisplay(x: Int, y: Int, coords: MotionEvent.PointerCoords): Boolean {
        val display = displayManager.getDisplay(Display.DEFAULT_DISPLAY)
        val videoWidth = videoWidth
        val videoHeight = videoHeight
        if (display == null || videoWidth <= 0 || videoHeight <= 0) {
            return false
        }

        val size = Point()
        display.getRealSize(size)

        val scale = minOf(videoWidth.toFloat() / size.x, videoHeight.toFloat() / size.y)
        val offsetX = (videoWidth - size.x * scale) / 2
        val offsetY = (videoHeight - size.y * scale) / 2

        coords.x = ((x - offsetX) / scale).coerceIn(0f, (size.x - 1).toFloat())
        coords.y = ((y - offsetY) / scale).coerceIn(0f, (size.y - 1).toFloat())
        return true
    }

    private fun injectTouch(now: Long, action: Int) {
        val count = pointers.size()
        val properties =
            Array(count) { i ->
                MotionEvent.PointerProperties().apply {
                    id = pointers.keyAt(i)
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
        val coords = Array(count) { i -> pointers.valueAt(i) }

        injectEvent(
            MotionEvent.obtain(
                touchDownTime,
                now,
                action,
                count,
                properties,
                coords,
                0,
                0,
                1.0f,
                1.0f,
                0,
                0,
                InputDevice.SOURCE_TOUCHSCREEN,
                0,
            )
        )
    }

    private fun injectEvent(event: InputEvent) {
        when (event) {
            is MotionEvent -> event.setDisplayId(Display.DEFAULT_DISPLAY)
            is KeyEvent -> event.setDisplayId(Display.DEFAULT_DISPLAY)
        }

        inputManager.injectInputEvent(event, InputManager.INJECT_INPUT_EVENT_MODE_ASYNC)

        if (event is MotionEvent) {
            event.recycle()
        }
    }

    companion object {
        private const val TAG = "ExtendedRemoteDisplay"

        // Must be kept in sync with UibcEvent::Type
        private const val UIBC_TOUCH_DOWN = 0
        private const val UIBC_TOUCH_UP = 1
        private const val UIBC_TOUCH_MOVE = 2
        private const val UIBC_KEY_DOWN = 3
        private const val UIBC_KEY_UP = 4
        private const val UIBC_VSCROLL = 5
        private const val UIBC_HSCROLL = 6

        init {
            System.loadLibrary("wfd_jni")
        }

        // Set in deviceInfo if the sink advertised a WFD R2 Device Information subelement,
        // same as QC's WfdCommon.
        private const val DEVICE_INFO_R2_SUPPORTED = 1 shl 14

        @JvmStatic
        fun listen(
            iface: String?,
            listener: RemoteDisplay.Listener?,
            handler: Handler?,
            context: Context,
        ): ExtendedRemoteDisplay = listen(iface, listener, handler, context, 0, "")

        @JvmStatic
        fun listen(
            iface: String?,
            listener: RemoteDisplay.Listener?,
            handler: Handler?,
            context: Context,
            deviceInfo: Int,
            deviceName: String?,
        ): ExtendedRemoteDisplay {
            requireNotNull(iface) { "iface must not be null" }
            requireNotNull(listener) { "listener must not be null" }
            requireNotNull(handler) { "handler must not be null" }

            val r2 = (deviceInfo and DEVICE_INFO_R2_SUPPORTED) != 0
            Log.i(TAG, "Listening for \"$deviceName\" on $iface, R2: $r2")

            return ExtendedRemoteDisplay(listener, handler, context).apply {
                startListening(iface, r2)
            }
        }

        private fun getSpecialKeyCode(c: Int): Int =
            when (c) {
                0x08 -> KeyEvent.KEYCODE_DEL
                0x09 -> KeyEvent.KEYCODE_TAB
                0x0a,
                0x0d -> KeyEvent.KEYCODE_ENTER
                0x1b -> KeyEvent.KEYCODE_ESCAPE
                0x7f -> KeyEvent.KEYCODE_FORWARD_DEL
                else -> KeyEvent.KEYCODE_UNKNOWN
            }
    }
}
