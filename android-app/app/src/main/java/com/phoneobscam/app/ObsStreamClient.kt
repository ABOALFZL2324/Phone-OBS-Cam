package com.phoneobscam.app

import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean

class ObsStreamClient(
    private val listener: Listener
) {
    interface Listener {
        fun onConnected()
        fun onDisconnected(reason: String)
        fun onControlCommand(action: String, value: Any?)
        fun onServerDiscovered(pcName: String, ip: String, port: Int)
    }

    companion object {
        private const val MAGIC = 0x504F4253
        private const val PKT_HELLO: Byte = 1
        private const val PKT_VIDEO_H264: Byte = 2
        private const val PKT_AUDIO_PCM: Byte = 3
        private const val PKT_CONTROL_JSON: Byte = 4
        private const val PKT_STATE_UPDATE: Byte = 6
        private const val DISCOVERY_PORT = 8767
    }

    private var socket: Socket? = null
    private var outStream: DataOutputStream? = null
    private val sendLock = Any()
    private val connected = AtomicBoolean(false)
    private val discovering = AtomicBoolean(false)
    private var discoverySocket: DatagramSocket? = null

    fun isConnected(): Boolean = connected.get()

    fun startDiscovery() {
        if (discovering.getAndSet(true)) return
        Thread {
            try {
                val ds = DatagramSocket(null).apply {
                    reuseAddress = true
                    bind(InetSocketAddress(DISCOVERY_PORT))
                    soTimeout = 3000
                }
                discoverySocket = ds
                val buf = ByteArray(512)
                while (discovering.get()) {
                    try {
                        val pkt = DatagramPacket(buf, buf.size)
                        ds.receive(pkt)
                        val msg = String(pkt.data, 0, pkt.length, Charsets.UTF_8)
                        // Format: PHONE_OBS_CAM|<PC_NAME>|<IP>|<PORT>
                        val parts = msg.split("|")
                        if (parts.size >= 4 && parts[0] == "PHONE_OBS_CAM") {
                            val pcName = parts[1]
                            val ip = parts[2]
                            val port = parts[3].toIntOrNull() ?: 8766
                            listener.onServerDiscovered(pcName, ip, port)
                        }
                    } catch (_: Exception) {
                    }
                }
            } catch (_: Exception) {
            } finally {
                try { discoverySocket?.close() } catch (_: Exception) {}
                discoverySocket = null
            }
        }.start()
    }

    fun stopDiscovery() {
        discovering.set(false)
        try { discoverySocket?.close() } catch (_: Exception) {}
    }

    fun connect(host: String, port: Int, phoneId: String, phoneName: String, width: Int, height: Int, fps: Int) {
        disconnect()
        Thread {
            try {
                val s = Socket()
                s.connect(InetSocketAddress(host, port), 5000)
                s.tcpNoDelay = true
                socket = s
                outStream = DataOutputStream(BufferedOutputStream(s.getOutputStream(), 65536))
                val inStream = DataInputStream(BufferedInputStream(s.getInputStream()))
                connected.set(true)

                val hello = JSONObject().apply {
                    put("phoneId", phoneId)
                    put("name", phoneName)
                    put("width", width)
                    put("height", height)
                    put("fps", fps)
                }.toString().toByteArray(Charsets.UTF_8)

                sendPacket(PKT_HELLO, hello)
                listener.onConnected()

                // Read control commands from OBS plugin
                while (connected.get()) {
                    val magic = inStream.readInt()
                    if (magic != MAGIC) break
                    val type = inStream.readByte()
                    val len = inStream.readInt()
                    if (len < 0 || len > 1024 * 1024) break
                    val payload = ByteArray(len)
                    inStream.readFully(payload)
                    if (type == PKT_CONTROL_JSON) {
                        val jsonStr = String(payload, Charsets.UTF_8)
                        try {
                            val obj = JSONObject(jsonStr)
                            val action = obj.optString("action")
                            val value = obj.opt("value")
                            if (action.isNotEmpty()) {
                                listener.onControlCommand(action, value)
                            }
                        } catch (_: Exception) {
                        }
                    }
                }
                disconnectInternal("Connection closed")
            } catch (e: Exception) {
                disconnectInternal(e.localizedMessage ?: "Connection failed")
            }
        }.start()
    }

    fun sendStateUpdate(stateJson: JSONObject) {
        if (!connected.get()) return
        try {
            sendPacket(PKT_STATE_UPDATE, stateJson.toString().toByteArray(Charsets.UTF_8))
        } catch (_: Exception) {
        }
    }

    fun sendVideoFrame(timestampUs: Long, h264Data: ByteArray) {
        if (!connected.get()) return
        val out = outStream ?: return
        synchronized(sendLock) {
            try {
                out.writeInt(MAGIC)
                out.writeByte(PKT_VIDEO_H264.toInt())
                out.writeInt(8 + h264Data.size)
                out.writeLong(timestampUs)
                out.write(h264Data)
                out.flush()
            } catch (_: Exception) {
                disconnectInternal("Send video failed")
            }
        }
    }

    fun sendAudioFrame(timestampUs: Long, pcmData: ByteArray, length: Int) {
        if (!connected.get() || length <= 0) return
        val out = outStream ?: return
        synchronized(sendLock) {
            try {
                out.writeInt(MAGIC)
                out.writeByte(PKT_AUDIO_PCM.toInt())
                out.writeInt(8 + length)
                out.writeLong(timestampUs)
                out.write(pcmData, 0, length)
                out.flush()
            } catch (_: Exception) {
                disconnectInternal("Send audio failed")
            }
        }
    }

    private fun sendPacket(type: Byte, payload: ByteArray) {
        val out = outStream ?: return
        synchronized(sendLock) {
            out.writeInt(MAGIC)
            out.writeByte(type.toInt())
            out.writeInt(payload.size)
            out.write(payload)
            out.flush()
        }
    }

    fun disconnect() {
        disconnectInternal("Disconnected")
    }

    private fun disconnectInternal(reason: String) {
        val wasConnected = connected.getAndSet(false)
        try { socket?.close() } catch (_: Exception) {}
        socket = null
        outStream = null
        if (wasConnected) {
            listener.onDisconnected(reason)
        }
    }
}
