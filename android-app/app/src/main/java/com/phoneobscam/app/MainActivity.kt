package com.phoneobscam.app

import android.Manifest
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import com.journeyapps.barcodescanner.ScanContract
import com.journeyapps.barcodescanner.ScanOptions
import com.phoneobscam.app.databinding.ActivityMainBinding
import java.util.UUID

class MainActivity : AppCompatActivity(), ObsStreamClient.Listener {

    private lateinit var binding: ActivityMainBinding
    private lateinit var streamClient: ObsStreamClient
    private lateinit var camStreamer: HardwareCamStreamer

    private val prefs by lazy { getSharedPreferences("phone_obs_cam_v2", MODE_PRIVATE) }
    private var dimEnabled = false
    private var isPersian = true
    private var pendingHostToConnect: String? = null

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
            onStateUpdated = { runOnUiThread { applyLocalizedUi() } }
        )

        setupClicks()
        applyLocalizedUi()
        streamClient.startDiscovery()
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
            if (streamClient.isConnected()) {
                streamClient.disconnect()
                camStreamer.stop()
                updateConnectionUi(false)
            } else {
                val hostStr = binding.etServerHost.text.toString().trim()
                if (hostStr.isEmpty()) {
                    val msg = if (isPersian) "آدرس IP کامپیوتر را وارد کنید" else "Enter PC IP address"
                    Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
                    return@setOnClickListener
                }
                startConnectionFlow(hostStr)
            }
        }

        binding.btnFlipCam.setOnClickListener { camStreamer.switchCamera() }
        binding.btnTorch.setOnClickListener { camStreamer.toggleTorch() }
        binding.btnFocus.setOnClickListener { camStreamer.triggerAutoFocus() }
        binding.btnMic.setOnClickListener { camStreamer.toggleMic() }
        binding.btnRes.setOnClickListener { camStreamer.cycleResolution() }
        binding.btnDim.setOnClickListener { setDimMode(true) }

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

    private fun setDimMode(enabled: Boolean) {
        dimEnabled = enabled
        binding.dimOverlay.visibility = if (enabled) View.VISIBLE else View.GONE
        val params = window.attributes
        params.screenBrightness = if (enabled) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        window.attributes = params
    }

    private fun applyLocalizedUi() {
        val connected = streamClient.isConnected()

        if (isPersian) {
            binding.btnLang.text = "EN"
            binding.tvIdleTitle.text = "دوربین خاموش است"
            binding.tvIdleSub.text = "تا زمان اتصال به OBS دوربین باز نمی‌شود • تصویر افقی ۱۶:۹"
            binding.tvLabelName.text = "نام دوربین در OBS:"
            binding.tvLabelServer.text = "آدرس کامپیوتر (IP:Port):"
            binding.btnConnect.text = if (connected) "توقف و قطع اتصال" else "شروع و اتصال به OBS"
            binding.btnFlipCam.text = if (camStreamer.facingBack) "🔄 عقب" else "🔄 جلو"
            binding.btnTorch.text = if (camStreamer.torchEnabled) "🔦 روشن" else "🔦 فلاش"
            binding.btnFocus.text = "🎯 فوکوس"
            binding.btnMic.text = if (camStreamer.micEnabled) "🎙️ صدا: روشن" else "🔇 صدا: قطع"
            binding.btnRes.text = "📺 ${camStreamer.resolution}"
            binding.btnDim.text = "🌙 تیره"
            binding.tvDimMsg.text = "حالت کم‌مصرف فعال است\nبرای روشن شدن صفحه دو بار ضربه بزنید"
            binding.tvStatus.text = if (connected) "متصل به OBS (در حال پخش)" else "آماده اتصال"
        } else {
            binding.btnLang.text = "فا"
            binding.tvIdleTitle.text = "Camera is Off"
            binding.tvIdleSub.text = "Camera opens only after connecting • 16:9 Landscape"
            binding.tvLabelName.text = "Camera Name in OBS:"
            binding.tvLabelServer.text = "PC Address (IP:Port):"
            binding.btnConnect.text = if (connected) "Stop & Disconnect" else "Start & Connect to OBS"
            binding.btnFlipCam.text = if (camStreamer.facingBack) "🔄 Back" else "🔄 Front"
            binding.btnTorch.text = if (camStreamer.torchEnabled) "🔦 ON" else "🔦 Flash"
            binding.btnFocus.text = "🎯 Focus"
            binding.btnMic.text = if (camStreamer.micEnabled) "🎙️ Mic: ON" else "🔇 Mic: OFF"
            binding.btnRes.text = "📺 ${camStreamer.resolution}"
            binding.btnDim.text = "🌙 Dim"
            binding.tvDimMsg.text = "Power Saving Mode Active\nDouble tap anywhere to wake screen"
            binding.tvStatus.text = if (connected) "Streaming to OBS" else "Ready to Connect"
        }

        binding.tvSpecs.text = "${camStreamer.resolution} • ${camStreamer.fps}fps • Landscape"
        binding.btnMic.setTextColor(Color.parseColor(if (camStreamer.micEnabled) "#6EE7B7" else "#FCA5A5"))
    }

    private fun updateConnectionUi(connected: Boolean) {
        binding.statusDot.setBackgroundColor(
            Color.parseColor(if (connected) "#10B981" else "#EF4444")
        )
        binding.btnConnect.backgroundTintList = ColorStateList.valueOf(
            Color.parseColor(if (connected) "#EF4444" else "#10B981")
        )
        binding.btnConnect.setTextColor(Color.parseColor(if (connected) "#FFFFFF" else "#022C22"))

        binding.previewSurface.visibility = if (connected) View.VISIBLE else View.INVISIBLE
        binding.idleCard.visibility = if (connected) View.GONE else View.VISIBLE
        applyLocalizedUi()
    }

    override fun onConnected() {
        runOnUiThread {
            updateConnectionUi(true)
            camStreamer.start()
        }
    }

    override fun onDisconnected(reason: String) {
        runOnUiThread {
            camStreamer.stop()
            updateConnectionUi(false)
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
