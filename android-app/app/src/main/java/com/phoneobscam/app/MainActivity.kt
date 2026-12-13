package com.phoneobscam.app

import android.Manifest
import android.content.pm.PackageManager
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

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { grants ->
        val camOk = grants[Manifest.permission.CAMERA] == true
        val micOk = grants[Manifest.permission.RECORD_AUDIO] == true
        if (camOk && micOk) {
            camStreamer.start()
        } else {
            Toast.makeText(this, "Camera & Microphone permissions are required", Toast.LENGTH_LONG).show()
        }
    }

    private val qrLauncher = registerForActivityResult(ScanContract()) { result ->
        val contents = result.contents ?: return@registerForActivityResult
        val clean = contents.removePrefix("ws://").removePrefix("tcp://").substringBefore("/")
        binding.etServerHost.setText(clean)
        prefs.edit().putString("last_host", clean).apply()
        connectToHost(clean)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        if (!prefs.contains("phone_id")) {
            prefs.edit().putString("phone_id", UUID.randomUUID().toString().take(8)).apply()
        }
        val savedName = prefs.getString("phone_name", Build.MODEL) ?: Build.MODEL
        val savedHost = prefs.getString("last_host", "") ?: ""
        binding.etPhoneName.setText(savedName)
        binding.etServerHost.setText(savedHost)

        streamClient = ObsStreamClient(this)
        camStreamer = HardwareCamStreamer(
            context = this,
            previewSurfaceView = binding.previewSurface,
            streamClient = streamClient,
            onStateUpdated = { runOnUiThread { updateUiLabels() } }
        )

        setupClicks()
        checkAndRequestPermissions()
        streamClient.startDiscovery()
    }

    private fun setupClicks() {
        binding.btnScanQr.setOnClickListener {
            val options = ScanOptions().apply {
                setDesiredBarcodeFormats(ScanOptions.QR_CODE)
                setPrompt("Scan QR Code from OBS Panel")
                setBeepEnabled(false)
                setOrientationLocked(false)
            }
            qrLauncher.launch(options)
        }

        binding.btnConnect.setOnClickListener {
            if (streamClient.isConnected()) {
                streamClient.disconnect()
                updateConnectionUi(false, "Disconnected")
            } else {
                val hostStr = binding.etServerHost.text.toString().trim()
                if (hostStr.isEmpty()) {
                    Toast.makeText(this, "Enter PC IP or wait for auto-discovery", Toast.LENGTH_SHORT).show()
                    return@setOnClickListener
                }
                connectToHost(hostStr)
            }
        }

        binding.btnFlipCam.setOnClickListener { camStreamer.switchCamera() }
        binding.btnTorch.setOnClickListener { camStreamer.toggleTorch() }
        binding.btnMic.setOnClickListener { camStreamer.toggleMic() }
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

        updateConnectionUi(false, "Connecting...")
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

    private fun checkAndRequestPermissions() {
        val needed = mutableListOf<String>()
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.CAMERA)
        }
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.RECORD_AUDIO)
        }
        if (needed.isEmpty()) {
            camStreamer.start()
        } else {
            permissionLauncher.launch(needed.toTypedArray())
        }
    }

    private fun setDimMode(enabled: Boolean) {
        dimEnabled = enabled
        binding.dimOverlay.visibility = if (enabled) View.VISIBLE else View.GONE
        val params = window.attributes
        params.screenBrightness = if (enabled) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        window.attributes = params
    }

    private fun updateUiLabels() {
        binding.tvSpecs.text = "${camStreamer.resolution} • ${camStreamer.fps}fps"
        binding.btnTorch.text = if (camStreamer.torchEnabled) "Flash: ON" else "Flash"
        binding.btnMic.text = if (camStreamer.micEnabled) "Mic: ON" else "Mic: OFF"
    }

    private fun updateConnectionUi(connected: Boolean, label: String) {
        binding.tvStatus.text = label
        binding.statusDot.setBackgroundColor(
            if (connected) Color.parseColor("#10B981") else Color.parseColor("#EF4444")
        )
        binding.btnConnect.text = if (connected) "Disconnect" else "Connect to OBS"
    }

    override fun onConnected() {
        runOnUiThread { updateConnectionUi(true, "Streaming to OBS") }
    }

    override fun onDisconnected(reason: String) {
        runOnUiThread { updateConnectionUi(false, "Disconnected ($reason)") }
    }

    override fun onServerDiscovered(pcName: String, ip: String, port: Int) {
        runOnUiThread {
            val found = "$ip:$port"
            binding.tvDiscovery.text = "Found OBS PC: $pcName ($found)"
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
