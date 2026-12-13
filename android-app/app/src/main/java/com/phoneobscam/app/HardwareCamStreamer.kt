package com.phoneobscam.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.params.MeteringRectangle
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaRecorder
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.Range
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import java.util.concurrent.atomic.AtomicBoolean

class HardwareCamStreamer(
    private val context: Context,
    private val previewSurfaceView: SurfaceView,
    private val streamClient: ObsStreamClient,
    private val onStateUpdated: () -> Unit
) {
    private val cameraManager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
    private var bgThread: HandlerThread? = null
    private var bgHandler: Handler? = null

    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraCaptureSession? = null
    private var previewBuilder: CaptureRequest.Builder? = null
    private var activeCameraId: String? = null
    private var sensorRect: Rect? = null

    private var encoder: MediaCodec? = null
    private var encoderSurface: Surface? = null
    private val encoding = AtomicBoolean(false)

    private var audioRecord: AudioRecord? = null
    private val recordingAudio = AtomicBoolean(false)

    private var spsPps: ByteArray? = null
    private var previewSurfaceReady = false
    private val active = AtomicBoolean(false)

    var facingBack: Boolean = true
        private set
    var resolution: String = "1080p"
        private set
    var fps: Int = 30
        private set
    var torchEnabled: Boolean = false
        private set
    var micEnabled: Boolean = true
        private set
    var zoomRatio: Float = 1.0f
        private set
    var maxZoomRatio: Float = 4.0f
        private set
    var exposureIndex: Int = 0
        private set
    var minExposure: Int = -4
        private set
    var maxExposure: Int = 4
        private set

    val videoWidth: Int
        get() = when (resolution) {
            "480p" -> 854
            "720p" -> 1280
            else -> 1920
        }

    val videoHeight: Int
        get() = when (resolution) {
            "480p" -> 480
            "720p" -> 720
            else -> 1080
        }

    init {
        previewSurfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                previewSurfaceReady = true
                holder.setFixedSize(videoWidth, videoHeight)
                if (active.get()) {
                    openCameraAndEncoder()
                }
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                previewSurfaceReady = false
                closeCameraAndEncoder()
            }
        })
    }

    fun start() {
        if (active.getAndSet(true)) return
        bgThread = HandlerThread("Cam2BgThread").apply { start() }
        bgHandler = Handler(bgThread!!.looper)

        previewSurfaceView.holder.setFixedSize(videoWidth, videoHeight)
        if (previewSurfaceReady || previewSurfaceView.holder.surface.isValid) {
            previewSurfaceReady = true
            openCameraAndEncoder()
        }
        startAudioCapture()
    }

    fun stop() {
        if (!active.getAndSet(false)) return
        torchEnabled = false
        zoomRatio = 1.0f
        recordingAudio.set(false)
        try { audioRecord?.stop(); audioRecord?.release() } catch (_: Exception) {}
        audioRecord = null
        closeCameraAndEncoder()
        bgThread?.quitSafely()
        bgThread = null
        bgHandler = null
        onStateUpdated()
    }

    private fun findCameraId(): String? {
        val targetFacing = if (facingBack) {
            CameraCharacteristics.LENS_FACING_BACK
        } else {
            CameraCharacteristics.LENS_FACING_FRONT
        }
        for (id in cameraManager.cameraIdList) {
            val chars = cameraManager.getCameraCharacteristics(id)
            if (chars.get(CameraCharacteristics.LENS_FACING) == targetFacing) {
                return id
            }
        }
        return cameraManager.cameraIdList.firstOrNull()
    }

    @SuppressLint("MissingPermission")
    private fun openCameraAndEncoder() {
        if (!active.get() || !previewSurfaceReady) return
        closeCameraAndEncoder()

        previewSurfaceView.holder.setFixedSize(videoWidth, videoHeight)
        setupEncoder()
        val camId = findCameraId() ?: return
        activeCameraId = camId

        try {
            val chars = cameraManager.getCameraCharacteristics(camId)
            sensorRect = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
            maxZoomRatio = (chars.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 4.0f).coerceAtLeast(1.0f)
            zoomRatio = zoomRatio.coerceIn(1.0f, maxZoomRatio)
            val expRange = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
            if (expRange != null) {
                minExposure = expRange.lower
                maxExposure = expRange.upper
                exposureIndex = exposureIndex.coerceIn(minExposure, maxExposure)
            }

            cameraManager.openCamera(camId, object : CameraDevice.StateCallback() {
                override fun onOpened(camera: CameraDevice) {
                    if (!active.get()) {
                        camera.close()
                        return
                    }
                    cameraDevice = camera
                    createCaptureSession()
                }

                override fun onDisconnected(camera: CameraDevice) {
                    camera.close()
                    cameraDevice = null
                }

                override fun onError(camera: CameraDevice, error: Int) {
                    camera.close()
                    cameraDevice = null
                }
            }, bgHandler)
        } catch (e: Exception) {
            e.printStackTrace()
        }
    }

    private fun setupEncoder() {
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, videoWidth, videoHeight).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, if (resolution == "1080p") 4_500_000 else 2_500_000)
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
            setInteger(MediaFormat.KEY_PRIORITY, 0)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N_MR1) {
                setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            }
        }

        val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        encoderSurface = codec.createInputSurface()
        codec.start()
        encoder = codec
        encoding.set(true)

        Thread {
            val info = MediaCodec.BufferInfo()
            while (encoding.get()) {
                val c = encoder ?: break
                val outIdx = try {
                    c.dequeueOutputBuffer(info, 10_000)
                } catch (_: Exception) {
                    break
                }
                if (outIdx >= 0) {
                    val buf = c.getOutputBuffer(outIdx)
                    if (buf != null && info.size > 0) {
                        buf.position(info.offset)
                        buf.limit(info.offset + info.size)
                        val bytes = ByteArray(info.size)
                        buf.get(bytes)

                        if ((info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                            spsPps = bytes
                        } else if ((info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0 && spsPps != null) {
                            val combined = ByteArray(spsPps!!.size + bytes.size)
                            System.arraycopy(spsPps!!, 0, combined, 0, spsPps!!.size)
                            System.arraycopy(bytes, 0, combined, spsPps!!.size, bytes.size)
                            streamClient.sendVideoFrame(info.presentationTimeUs, combined)
                        } else {
                            streamClient.sendVideoFrame(info.presentationTimeUs, bytes)
                        }
                    }
                    try {
                        c.releaseOutputBuffer(outIdx, false)
                    } catch (_: Exception) {
                    }
                }
            }
        }.start()
    }

    private fun applyZoomToBuilder(builder: CaptureRequest.Builder) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            builder.set(CaptureRequest.CONTROL_ZOOM_RATIO, zoomRatio)
        } else {
            val rect = sensorRect ?: return
            val cropW = (rect.width() / zoomRatio).toInt().coerceAtLeast(1)
            val cropH = (rect.height() / zoomRatio).toInt().coerceAtLeast(1)
            val cx = rect.centerX()
            val cy = rect.centerY()
            val crop = Rect(cx - cropW / 2, cy - cropH / 2, cx + cropW / 2, cy + cropH / 2)
            builder.set(CaptureRequest.SCALER_CROP_REGION, crop)
        }
    }

    @Suppress("DEPRECATION")
    private fun createCaptureSession() {
        val cam = cameraDevice ?: return
        val encSurf = encoderSurface ?: return
        val prevSurf = previewSurfaceView.holder.surface
        if (!prevSurf.isValid) return

        try {
            val builder = cam.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
                addTarget(prevSurf)
                addTarget(encSurf)
                set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO)
                set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(fps, fps))
                set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, exposureIndex)
                applyZoomToBuilder(this)
                if (facingBack && torchEnabled) {
                    set(CaptureRequest.FLASH_MODE, CaptureRequest.FLASH_MODE_TORCH)
                }
            }
            previewBuilder = builder

            cam.createCaptureSession(listOf(prevSurf, encSurf), object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(session: CameraCaptureSession) {
                    if (!active.get()) {
                        session.close()
                        return
                    }
                    captureSession = session
                    try {
                        session.setRepeatingRequest(builder.build(), null, bgHandler)
                    } catch (_: Exception) {
                    }
                    onStateUpdated()
                }

                override fun onConfigureFailed(session: CameraCaptureSession) {}
            }, bgHandler)
        } catch (e: Exception) {
            e.printStackTrace()
        }
    }

    @SuppressLint("MissingPermission")
    private fun startAudioCapture() {
        val sampleRate = 48000
        val minBuf = AudioRecord.getMinBufferSize(
            sampleRate,
            AudioFormat.CHANNEL_IN_MONO,
            AudioFormat.ENCODING_PCM_16BIT
        )
        val bufSize = (minBuf * 2).coerceAtLeast(3840)

        try {
            val rec = AudioRecord(
                MediaRecorder.AudioSource.MIC,
                sampleRate,
                AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT,
                bufSize
            )
            if (rec.state != AudioRecord.STATE_INITIALIZED) return
            rec.startRecording()
            audioRecord = rec
            recordingAudio.set(true)

            Thread {
                val pcmBuf = ByteArray(1920)
                while (recordingAudio.get() && active.get()) {
                    val read = rec.read(pcmBuf, 0, pcmBuf.size)
                    if (read > 0 && micEnabled) {
                        streamClient.sendAudioFrame(System.nanoTime() / 1000L, pcmBuf, read)
                    }
                }
            }.start()
        } catch (e: Exception) {
            e.printStackTrace()
        }
    }

    fun switchCamera() {
        facingBack = !facingBack
        if (!facingBack) torchEnabled = false
        zoomRatio = 1.0f
        if (active.get()) openCameraAndEncoder()
        onStateUpdated()
    }

    fun cycleResolution() {
        val next = when (resolution) {
            "480p" -> "720p"
            "720p" -> "1080p"
            else -> "480p"
        }
        setResolution(next)
    }

    fun setResolution(newRes: String) {
        if (newRes != "480p" && newRes != "720p" && newRes != "1080p") return
        if (resolution == newRes) return
        resolution = newRes
        if (active.get()) openCameraAndEncoder()
        onStateUpdated()
    }

    fun setFps(newFps: Int) {
        val clamped = when {
            newFps <= 24 -> 24
            newFps <= 30 -> 30
            else -> 60
        }
        if (fps == clamped) return
        fps = clamped
        if (active.get()) openCameraAndEncoder()
        onStateUpdated()
    }

    fun setZoom(ratio: Float) {
        zoomRatio = ratio.coerceIn(1.0f, maxZoomRatio)
        val builder = previewBuilder ?: return
        val session = captureSession ?: return
        try {
            applyZoomToBuilder(builder)
            session.setRepeatingRequest(builder.build(), null, bgHandler)
        } catch (_: Exception) {
        }
        onStateUpdated()
    }

    fun setExposure(index: Int) {
        exposureIndex = index.coerceIn(minExposure, maxExposure)
        val builder = previewBuilder ?: return
        val session = captureSession ?: return
        try {
            builder.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, exposureIndex)
            session.setRepeatingRequest(builder.build(), null, bgHandler)
        } catch (_: Exception) {
        }
        onStateUpdated()
    }

    fun toggleTorch() {
        if (!facingBack || !active.get()) return
        torchEnabled = !torchEnabled
        val builder = previewBuilder ?: return
        val session = captureSession ?: return
        try {
            builder.set(
                CaptureRequest.FLASH_MODE,
                if (torchEnabled) CaptureRequest.FLASH_MODE_TORCH else CaptureRequest.FLASH_MODE_OFF
            )
            session.setRepeatingRequest(builder.build(), null, bgHandler)
        } catch (_: Exception) {
        }
        onStateUpdated()
    }

    fun toggleMic() {
        micEnabled = !micEnabled
        onStateUpdated()
    }

    fun triggerAutoFocus() {
        if (!active.get()) return
        val builder = previewBuilder ?: return
        val session = captureSession ?: return
        try {
            builder.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START)
            session.capture(builder.build(), null, bgHandler)
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
            session.setRepeatingRequest(builder.build(), null, bgHandler)
        } catch (_: Exception) {
        }
    }

    fun focusAt(normX: Float, normY: Float) {
        if (!active.get()) return
        val rect = sensorRect ?: return
        val builder = previewBuilder ?: return
        val session = captureSession ?: return
        try {
            val cx = (normX.coerceIn(0f, 1f) * rect.width()).toInt()
            val cy = (normY.coerceIn(0f, 1f) * rect.height()).toInt()
            val half = (rect.width() * 0.08f).toInt().coerceAtLeast(50)
            val area = Rect(
                (cx - half).coerceIn(0, rect.width() - 1),
                (cy - half).coerceIn(0, rect.height() - 1),
                (cx + half).coerceIn(1, rect.width()),
                (cy + half).coerceIn(1, rect.height())
            )
            val metering = arrayOf(MeteringRectangle(area, MeteringRectangle.METERING_WEIGHT_MAX))
            builder.set(CaptureRequest.CONTROL_AF_REGIONS, metering)
            builder.set(CaptureRequest.CONTROL_AE_REGIONS, metering)
            builder.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_AUTO)
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START)
            session.capture(builder.build(), null, bgHandler)
            builder.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
            session.setRepeatingRequest(builder.build(), null, bgHandler)
        } catch (_: Exception) {
        }
    }

    private fun closeCameraAndEncoder() {
        encoding.set(false)
        try { captureSession?.close() } catch (_: Exception) {}
        captureSession = null
        try { cameraDevice?.close() } catch (_: Exception) {}
        cameraDevice = null
        try { encoder?.stop(); encoder?.release() } catch (_: Exception) {}
        encoder = null
        try { encoderSurface?.release() } catch (_: Exception) {}
        encoderSurface = null
        spsPps = null
    }

    fun release() {
        stop()
    }
}
