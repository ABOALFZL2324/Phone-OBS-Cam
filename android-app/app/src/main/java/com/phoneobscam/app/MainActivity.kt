package com.phoneobscam.app

import android.Manifest
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import android.view.WindowManager
import android.widget.SeekBar
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.journeyapps.barcodescanner.ScanContract
import com.journeyapps.barcodescanner.ScanOptions
import com.phoneobscam.app.databinding.ActivityMainBinding
import org.json.JSONObject
import java.util.Locale
import java.util.UUID

class MainActivity : AppCompatActivity(), ObsStreamClient.Listener {

    private lateinit var binding: ActivityMainBinding
    private lateinit var streamClient: ObsStreamClient
    private lateinit var camStreamer: HardwareCamStreamer

    private val prefs by lazy { getSharedPreferences("phone_obs_cam_v2", MODE_PRIVATE) }
    private var dimEnabled = false
    private var isPersian = true
    private var pendingHostToConnect: String? = null
    private var updatingSeekBar = false

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { grants ->
        val camOk = grants[Manifest.permission.CAMERA] == true
        val micOk = grants[Manifest.permission.RECORD_AUDIO] == true
        if (camOk && micOk) {
            pendingHostToConnect?.let {
                pendingHostToConnect = null
                connectToHost(it)
            }
        } else {
            val msg = if (isPersian) "دسترسی دوربین و میکروفون لازم است" else "Camera & Microphone permissions are required"
            Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
        }
    }

    private val qrLauncher = registerForActivityResult(ScanContract()) { result ->
        val contents = result.contents ?: return@registerForActivityResult
        val clean = contents.removePrefix("ws://").removePrefix("tcp://").substringBefore("/")
        binding.etServerHost.setText(clean)
        prefs.edit().putString("last_host", clean).apply()
        startConnectionFlow(clean)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        if (!prefs.contains("phone_id")) {
            prefs.edit().putString("phone_id", UUID.randomUUID().toString().take(8)).apply()
        }
        isPersian = prefs.getBoolean("lang_fa", true)

        val savedName = prefs.getString("phone_name", Build.MODEL) ?: Build.MODEL
        val savedHost = prefs.getString("last_host", "") ?: ""
        binding.etPhoneName.setText(savedName)
        binding.etServerHost.setText(savedHost)

        streamClient = ObsStreamClient(this)
        camStreamer = HardwareCamStreamer(
            context = this,
            previewSurfaceView = binding.previewSurface,
            streamClient = streamClient,
            onStateUpdated = {
                runOnUiThread { applyLocalizedUi() }
                sendCurrentState()
            }
        )

        setupClicks()
        setupTouchGestures()
        setupBackHandler()
        applyLocalizedUi()
        streamClient.startDiscovery()
    }

    private fun setupBackHandler() {
        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (dimEnabled) {
                    setDimMode(false)
                } else if (streamClient.isConnected()) {
                    streamClient.disconnect()
                    camStreamer.stop()
                    updateStreamMode(false)
                } else {
                    isEnabled = false
                    onBackPressedDispatcher.onBackPressed()
                }
            }
        })
    }

    private fun setupClicks() {
        binding.btnLang.setOnClickListener {
            isPersian = !isPersian
            prefs.edit().putBoolean("lang_fa", isPersian).apply()
            applyLocalizedUi()
        }

        binding.btnScanQr.setOnClickListener {
            val options = ScanOptions().apply {
                setDesiredBarcodeFormats(ScanOptions.QR_CODE)
                setPrompt(if (isPersian) "کد QR پنل OBS را اسکن کنید" else "Scan QR Code from OBS Panel")
                setBeepEnabled(false)
                setOrientationLocked(false)
            }
            qrLauncher.launch(options)
        }

        binding.btnConnect.setOnClickListener {
            val hostStr = binding.etServerHost.text.toString().trim()
            if (hostStr.isEmpty()) {
                val msg = if (isPersian) "آدرس IP کامپیوتر را وارد کنید" else "Enter PC IP address"
                Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            startConnectionFlow(hostStr)
        }

        binding.btnIdleCam.setOnClickListener { camStreamer.switchCamera() }
        binding.btnIdleRes.setOnClickListener { camStreamer.cycleResolution() }

        binding.btnDisconnect.setOnClickListener {
            streamClient.disconnect()
            camStreamer.stop()
            updateStreamMode(false)
        }

        binding.btnFlipCam.setOnClickListener { camStreamer.switchCamera() }
        binding.btnTorch.setOnClickListener { camStreamer.toggleTorch() }
        binding.btnFocus.setOnClickListener { camStreamer.triggerAutoFocus() }
        binding.btnMic.setOnClickListener { camStreamer.toggleMic() }
        binding.btnRes.setOnClickListener { camStreamer.cycleResolution() }
        binding.btnDim.setOnClickListener { setDimMode(true) }

        binding.zoomSeekBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(seekBar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (!fromUser || updatingSeekBar) return
                val maxZ = camStreamer.maxZoomRatio.coerceAtLeast(1.0f)
                val targetZoom = 1.0f + (progress / 100f) * (maxZ - 1.0f)
                camStreamer.setZoom(targetZoom)
            }
            override fun onStartTrackingTouch(seekBar: SeekBar?) {}
            override fun onStopTrackingTouch(seekBar: SeekBar?) {}
        })

        val doubleTap = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onDoubleTap(e: MotionEvent): Boolean {
                setDimMode(false)
                return true
            }
        })
        binding.dimOverlay.setOnTouchListener { _, event ->
            doubleTap.onTouchEvent(event)
            true
        }
    }

    private fun setupTouchGestures() {
        binding.zoomSeekBar.max = 100

        val scaleDetector = ScaleGestureDetector(this, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val nextZoom = camStreamer.zoomRatio * detector.scaleFactor
                camStreamer.setZoom(nextZoom)
                return true
            }
        })

        val tapDetector = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean {
                val w = binding.previewSurface.width.coerceAtLeast(1)
                val h = binding.previewSurface.height.coerceAtLeast(1)
                val nx = e.x / w.toFloat()
                val ny = e.y / h.toFloat()
                camStreamer.focusAt(nx, ny)
                showFocusRing(e.x, e.y)
                return true
            }
        })

        binding.previewSurface.setOnTouchListener { _, event ->
            scaleDetector.onTouchEvent(event)
            tapDetector.onTouchEvent(event)
            true
        }
    }

    private fun showFocusRing(x: Float, y: Float) {
        val ring = binding.focusRing
        ring.x = x - ring.width / 2f
        ring.y = y - ring.height / 2f
        ring.visibility = View.VISIBLE
        ring.removeCallbacks(hideFocusRunnable)
        ring.postDelayed(hideFocusRunnable, 800)
    }

    private val hideFocusRunnable = Runnable {
        binding.focusRing.visibility = View.GONE
    }

    private fun startConnectionFlow(hostPort: String) {
        val camGranted = ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED
        val micGranted = ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        if (camGranted && micGranted) {
            connectToHost(hostPort)
        } else {
            pendingHostToConnect = hostPort
            permissionLauncher.launch(arrayOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO))
        }
    }

    private fun connectToHost(hostPort: String) {
        val parts = hostPort.split(":")
        val host = parts[0].trim()
        val port = parts.getOrNull(1)?.toIntOrNull() ?: 8766

        val phoneId = prefs.getString("phone_id", "phone-1") ?: "phone-1"
        val phoneName = binding.etPhoneName.text.toString().trim().ifEmpty { Build.MODEL }

        prefs.edit()
            .putString("last_host", "$host:$port")
            .putString("phone_name", phoneName)
            .apply()

        binding.tvStatus.text = if (isPersian) "در حال اتصال..." else "Connecting..."
        streamClient.connect(
            host = host,
            port = port,
            phoneId = phoneId,
            phoneName = phoneName,
            width = camStreamer.videoWidth,
            height = camStreamer.videoHeight,
            fps = camStreamer.fps
        )
    }

    private fun setFullscreen(fullscreen: Boolean) {
        val controller = WindowCompat.getInsetsController(window, window.decorView)
        if (fullscreen) {
            requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
            controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsetsCompat.Type.systemBars())
        } else {
            requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
            controller.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    private fun sendCurrentState() {
        if (!streamClient.isConnected()) return
        val state = JSONObject().apply {
            put("width", camStreamer.videoWidth)
            put("height", camStreamer.videoHeight)
            put("fps", camStreamer.fps)
            put("resolution", camStreamer.resolution)
            put("facing", if (camStreamer.facingBack) "back" else "front")
            put("torch", camStreamer.torchEnabled)
            put("mic", camStreamer.micEnabled)
            put("zoom", camStreamer.zoomRatio.toDouble())
            put("maxZoom", camStreamer.maxZoomRatio.toDouble())
            put("exposure", camStreamer.exposureIndex)
            put("minExposure", camStreamer.minExposure)
            put("maxExposure", camStreamer.maxExposure)
            put("dim", dimEnabled)
        }
        streamClient.sendStateUpdate(state)
    }

    private fun setDimMode(enabled: Boolean) {
        dimEnabled = enabled
        binding.dimOverlay.visibility = if (enabled) View.VISIBLE else View.GONE
        val params = window.attributes
        params.screenBrightness = if (enabled) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        window.attributes = params
        sendCurrentState()
    }

    private fun applyLocalizedUi() {
        val connected = streamClient.isConnected()

        if (isPersian) {
            binding.btnLang.text = "EN"
            binding.tvIdleTitle.text = "دوربین خاموش است"
            binding.tvIdleSub.text = "پس از اتصال، صفحه به حالت تمام‌صفحه افقی (مثل دوربین گوشی) باز می‌شود"
            binding.tvLabelName.text = "نام دوربین در OBS:"
            binding.tvLabelServer.text = "آدرس کامپیوتر (IP:Port):"
            binding.btnConnect.text = "شروع و اتصال به OBS"
            binding.btnIdleCam.text = if (camStreamer.facingBack) "🔄 دوربین: عقب" else "🔄 دوربین: جلو"
            binding.btnIdleRes.text = "📺 کیفیت: ${camStreamer.resolution}"
            binding.tvDimMsg.text = "حالت کم‌مصرف فعال است\nبرای روشن شدن صفحه دو بار ضربه بزنید"
            binding.tvStatus.text = if (connected) "متصل به OBS" else "آماده اتصال"
        } else {
            binding.btnLang.text = "فا"
            binding.tvIdleTitle.text = "Camera is Off"
            binding.tvIdleSub.text = "Opens in fullscreen landscape camera mode once connected to OBS"
            binding.tvLabelName.text = "Camera Name in OBS:"
            binding.tvLabelServer.text = "PC Address (IP:Port):"
            binding.btnConnect.text = "Start & Connect to OBS"
            binding.btnIdleCam.text = if (camStreamer.facingBack) "🔄 Camera: Back" else "🔄 Camera: Front"
            binding.btnIdleRes.text = "📺 Quality: ${camStreamer.resolution}"
            binding.tvDimMsg.text = "Power Saving Mode Active\nDouble tap anywhere to wake screen"
            binding.tvStatus.text = if (connected) "Connected to OBS" else "Ready to Connect"
        }

        binding.tvLiveSpecs.text = "● LIVE  ${camStreamer.resolution} • ${camStreamer.fps}fps"
        binding.btnRes.text = camStreamer.resolution
        binding.btnTorch.setTextColor(Color.parseColor(if (camStreamer.torchEnabled) "#FACC15" else "#FFFFFF"))
        binding.btnMic.text = if (camStreamer.micEnabled) "🎙️" else "🔇"
        binding.btnMic.setTextColor(Color.parseColor(if (camStreamer.micEnabled) "#6EE7B7" else "#FCA5A5"))

        binding.tvZoomVal.text = String.format(Locale.US, "%.1fx", camStreamer.zoomRatio)
        val maxZ = camStreamer.maxZoomRatio.coerceAtLeast(1.01f)
        val pct = (((camStreamer.zoomRatio - 1.0f) / (maxZ - 1.0f)) * 100f).toInt().coerceIn(0, 100)
        updatingSeekBar = true
        binding.zoomSeekBar.progress = pct
        updatingSeekBar = false
    }

    private fun updateStreamMode(streaming: Boolean) {
        binding.statusDot.setBackgroundColor(
            Color.parseColor(if (streaming) "#10B981" else "#EF4444")
        )
        binding.idleContainer.visibility = if (streaming) View.GONE else View.VISIBLE
        binding.streamContainer.visibility = if (streaming) View.VISIBLE else View.GONE
        setFullscreen(streaming)
        if (!streaming && dimEnabled) {
            setDimMode(false)
        }
        applyLocalizedUi()
    }

    override fun onConnected() {
        runOnUiThread {
            updateStreamMode(true)
            camStreamer.start()
            sendCurrentState()
        }
    }

    override fun onDisconnected(reason: String) {
        runOnUiThread {
            camStreamer.stop()
            updateStreamMode(false)
        }
    }

    override fun onServerDiscovered(pcName: String, ip: String, port: Int) {
        runOnUiThread {
            val found = "$ip:$port"
            binding.tvDiscovery.text = if (isPersian) {
                "کامپیوتر OBS پیدا شد: $pcName ($found)"
            } else {
                "Found OBS PC: $pcName ($found)"
            }
            if (binding.etServerHost.text.toString().isBlank() && !streamClient.isConnected()) {
                binding.etServerHost.setText(found)
            }
        }
    }

    override fun onControlCommand(action: String, value: Any?) {
        runOnUiThread {
            when (action) {
                "switch_camera" -> camStreamer.switchCamera()
                "toggle_torch" -> camStreamer.toggleTorch()
                "toggle_mic" -> camStreamer.toggleMic()
                "toggle_dim" -> setDimMode(!dimEnabled)
                "auto_focus" -> camStreamer.triggerAutoFocus()
                "set_resolution" -> (value as? String)?.let { camStreamer.setResolution(it) }
                "set_fps" -> (value as? Number)?.let { camStreamer.setFps(it.toInt()) }
                "set_zoom" -> (value as? Number)?.let { camStreamer.setZoom(it.toFloat()) }
                "zoom_in" -> camStreamer.setZoom(camStreamer.zoomRatio + 0.3f)
                "zoom_out" -> camStreamer.setZoom(camStreamer.zoomRatio - 0.3f)
                "set_exposure" -> (value as? Number)?.let { camStreamer.setExposure(it.toInt()) }
            }
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        streamClient.stopDiscovery()
        streamClient.disconnect()
        camStreamer.release()
    }
}
