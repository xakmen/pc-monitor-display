package com.pcmonitor.setup

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.URL
import java.util.UUID

/** GATT layout of the device's setup service; must match firmware/src/main.cpp. */
private object Uuids {
    val service: UUID = UUID.fromString("7d2e0001-4c1a-4f6b-9b6e-5a3c8f1d2b90")
    val config: UUID = UUID.fromString("7d2e0002-4c1a-4f6b-9b6e-5a3c8f1d2b90")
    val command: UUID = UUID.fromString("7d2e0003-4c1a-4f6b-9b6e-5a3c8f1d2b90")
    val status: UUID = UUID.fromString("7d2e0004-4c1a-4f6b-9b6e-5a3c8f1d2b90")
    val scan: UUID = UUID.fromString("7d2e0005-4c1a-4f6b-9b6e-5a3c8f1d2b90")
    val clientConfig: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
}

private const val DISCOVERY_PORT = 4210

data class FoundDevice(val address: String, val name: String, val rssi: Int)

data class WifiNetwork(val ssid: String, val rssi: Int, val secured: Boolean)

/**
 * Idle: no device chosen yet. BleConnecting / Setup: first-time setup over Bluetooth, with the
 * device in its setup mode. Searching: a device is remembered but does not answer on the network.
 * Ready: talking to it over Wi-Fi.
 */
enum class LinkState { Idle, BleConnecting, Setup, Searching, Ready }

/**
 * The app's connection to the device. Day to day that is HTTP over the local network, polled once
 * a second; Bluetooth is used only to put the device on Wi-Fi and to learn its key and address.
 * Both carry the same "key=value" lines, so the rest of the app does not care which is in use.
 *
 * All state is Compose state, touched only on the main thread. The Bluetooth half needs the
 * Bluetooth runtime permissions; the Wi-Fi half needs none.
 */
@SuppressLint("MissingPermission")
class DeviceLink(private val context: Context) {
    private val main = Handler(Looper.getMainLooper())
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private val adapter: BluetoothAdapter? =
        (context.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager).adapter
    private val prefs = context.getSharedPreferences("link", Context.MODE_PRIVATE)

    var scanning by mutableStateOf(false)
        private set
    val found = mutableStateListOf<FoundDevice>()
    var deviceName by mutableStateOf(prefs.getString("name", "").orEmpty())
        private set
    var deviceIp by mutableStateOf(prefs.getString("ip", "").orEmpty())
        private set
    private var deviceKey = prefs.getString("key", "").orEmpty()
    var state by mutableStateOf(if (deviceKey.isEmpty()) LinkState.Idle else LinkState.Searching)
        private set

    /** Settings as last read from the device. Secrets appear only as `*_set` flags. */
    var config by mutableStateOf<Map<String, String>>(emptyMap())
        private set

    /** Changes whenever [config] does, so forms know to reload their fields. */
    var configVersion by mutableIntStateOf(0)
        private set
    var status by mutableStateOf<Map<String, String>>(emptyMap())
        private set

    /** Networks the device sees; null until a scan has finished. */
    var networks by mutableStateOf<List<WifiNetwork>?>(null)
        private set
    var wifiScanRunning by mutableStateOf(false)
        private set

    /** One-shot text for a snackbar; the UI clears it after showing. */
    var message by mutableStateOf<String?>(null)

    val bluetoothEnabled: Boolean get() = adapter?.isEnabled == true
    val hasSavedDevice: Boolean get() = deviceKey.isNotEmpty()
    private val overBluetooth: Boolean get() = state == LinkState.Setup

    private fun parseLines(text: String): Map<String, String> =
        text.lines().mapNotNull { line ->
            val eq = line.indexOf('=')
            if (eq <= 0) null else line.substring(0, eq) to line.substring(eq + 1)
        }.toMap()

    private fun parseNetworks(text: String): List<WifiNetwork> =
        text.lines().mapNotNull { line ->
            val parts = line.split('\t')
            if (parts.size < 3 || parts[0].isEmpty()) null
            else WifiNetwork(parts[0], parts[1].toIntOrNull() ?: 0, parts[2] == "1")
        }

    // ====================== Wi-Fi: the everyday link ======================

    private var pollJob: Job? = null
    private val httpLock = Mutex()
    private var scanSeqBefore: String? = null

    /** Call when the app comes to the foreground. */
    fun resume() {
        if (!hasSavedDevice || pollJob?.isActive == true) return
        pollJob = scope.launch { pollLoop() }
    }

    /** Call when the app goes to the background: no point in polling an invisible screen. */
    fun pause() {
        pollJob?.cancel()
        pollJob = null
    }

    private suspend fun pollLoop() {
        var failures = 0
        while (scope.isActive && hasSavedDevice) {
            if (state != LinkState.Ready) {
                val text = if (deviceIp.isEmpty()) null else http("GET", "/config")
                if (text == null) {
                    // Maybe the router gave the device another address since last time.
                    discover()
                    delay(1_500)
                    continue
                }
                config = parseLines(text)
                configVersion++
                failures = 0
                state = LinkState.Ready
            }
            val text = http("GET", "/status")
            if (text != null) {
                failures = 0
                gotStatus(text)
            } else if (++failures >= 3 && state == LinkState.Ready) {
                state = LinkState.Searching
            }
            delay(1_000)
        }
    }

    private suspend fun gotStatus(text: String) {
        status = parseLines(text)
        // The device bumps `scan` when a Wi-Fi scan it was asked for has finished.
        if (wifiScanRunning && status["scan"] != scanSeqBefore && status["scanning"] != "1") {
            networks = parseNetworks(http("GET", "/scan").orEmpty())
            main.removeCallbacks(wifiScanTimeout)
            wifiScanRunning = false
        }
    }

    /** One request to the device; null when it did not answer properly. */
    private suspend fun http(method: String, path: String, body: String? = null): String? {
        val ip = deviceIp
        val key = deviceKey
        if (ip.isEmpty() || key.isEmpty()) return null
        var forbidden = false
        val result = httpLock.withLock {
            withContext(Dispatchers.IO) {
                var connection: HttpURLConnection? = null
                try {
                    connection = URL("http://$ip$path").openConnection() as HttpURLConnection
                    connection.requestMethod = method
                    connection.connectTimeout = 2_500
                    connection.readTimeout = 4_000
                    connection.setRequestProperty("X-Key", key)
                    if (body != null) {
                        connection.doOutput = true
                        connection.setRequestProperty("Content-Type", "text/plain; charset=utf-8")
                        connection.outputStream.use { it.write(body.toByteArray()) }
                    }
                    when (connection.responseCode) {
                        200 -> connection.inputStream.bufferedReader().readText()
                        403 -> {
                            forbidden = true
                            null
                        }
                        else -> null
                    }
                } catch (e: Exception) {
                    null
                } finally {
                    connection?.disconnect()
                }
            }
        }
        if (forbidden && hasSavedDevice) {
            message = "Пристрій не впізнав цей телефон. Налаштуйте його заново."
            forget()
        }
        return result
    }

    /** Asks the whole network "who is PC Monitor?"; the device answers with its name. */
    private suspend fun discover() {
        val name = deviceName
        val address = withContext(Dispatchers.IO) {
            try {
                DatagramSocket().use { socket ->
                    socket.broadcast = true
                    socket.soTimeout = 1_500
                    val question = "pcmon?".toByteArray()
                    socket.send(DatagramPacket(question, question.size, InetAddress.getByName("255.255.255.255"), DISCOVERY_PORT))
                    val reply = DatagramPacket(ByteArray(64), 64)
                    val deadline = System.currentTimeMillis() + 1_500
                    var found: String? = null
                    while (found == null && System.currentTimeMillis() < deadline) {
                        socket.receive(reply)
                        if (String(reply.data, 0, reply.length) == "pcmon=$name") found = reply.address.hostAddress
                    }
                    found
                }
            } catch (e: Exception) {
                null
            }
        }
        if (address != null && address != deviceIp && hasSavedDevice) {
            deviceIp = address
            prefs.edit().putString("ip", address).apply()
        }
    }

    // ====================== Bluetooth: first-time setup ======================

    private val stopScanTask = Runnable { stopScan() }

    private val scanCallback = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            val name = result.scanRecord?.deviceName ?: result.device.name ?: "PC Monitor"
            val item = FoundDevice(result.device.address, name, result.rssi)
            main.post {
                val index = found.indexOfFirst { it.address == item.address }
                if (index >= 0) found[index] = item else found.add(item)
            }
        }

        override fun onScanFailed(errorCode: Int) {
            main.post {
                scanning = false
                message = "Не вдалося почати пошук (код $errorCode)"
            }
        }
    }

    fun startScan() {
        val scanner = adapter?.bluetoothLeScanner ?: return
        if (scanning) return
        found.clear()
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(Uuids.service)).build()
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        scanner.startScan(listOf(filter), settings, scanCallback)
        scanning = true
        main.postDelayed(stopScanTask, 30_000)
    }

    fun stopScan() {
        main.removeCallbacks(stopScanTask)
        if (!scanning) return
        runCatching { adapter?.bluetoothLeScanner?.stopScan(scanCallback) }
        scanning = false
    }

    private sealed interface Op {
        val uuid: UUID

        data class Read(override val uuid: UUID) : Op
        class Write(override val uuid: UUID, val data: ByteArray, val done: (Boolean) -> Unit) : Op
        data class Subscribe(override val uuid: UUID) : Op
    }

    private var gatt: BluetoothGatt? = null
    private val queue = ArrayDeque<Op>()
    private var current: Op? = null

    private val connectTimeout = Runnable {
        if (state == LinkState.BleConnecting) {
            closeBluetooth()
            state = LinkState.Idle
            message = "Не вдалося підключитися. Перевірте, що на пристрої відкрито «НАЛАШТУВАННЯ»."
        }
    }
    // A lost callback would otherwise stall the queue for good.
    private val opTimeout = Runnable { finishOp(false, null) }
    private val wifiScanTimeout = Runnable {
        if (wifiScanRunning) {
            wifiScanRunning = false
            networks = emptyList()
        }
    }

    /** Starts setup with a device picked from the Bluetooth scan list. */
    fun connect(device: FoundDevice) {
        val adapter = adapter ?: return
        stopScan()
        closeBluetooth()
        deviceName = device.name
        state = LinkState.BleConnecting
        gatt = adapter.getRemoteDevice(device.address)
            .connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
        main.postDelayed(connectTimeout, 15_000)
    }

    private fun closeBluetooth() {
        main.removeCallbacks(connectTimeout)
        main.removeCallbacks(opTimeout)
        main.removeCallbacks(wifiScanTimeout)
        gatt?.let {
            runCatching { it.disconnect() }
            runCatching { it.close() }
        }
        gatt = null
        queue.clear()
        current = null
        wifiScanRunning = false
        networks = null
    }

    /** Leaves Bluetooth setup without finishing it. */
    fun cancelSetup() {
        closeBluetooth()
        config = emptyMap()
        status = emptyMap()
        state = if (hasSavedDevice) LinkState.Searching else LinkState.Idle
        resume()
    }

    /**
     * Setup is done once the device is on Wi-Fi: remember its key and address, tell it to switch
     * Bluetooth off, and carry on over the network.
     */
    fun finishSetup() {
        val key = config["key"].orEmpty()
        val ip = status["ip"].orEmpty()
        if (state != LinkState.Setup || key.isEmpty() || ip.isEmpty()) return
        prefs.edit().putString("name", deviceName).putString("key", key).putString("ip", ip).apply()
        deviceKey = key
        deviceIp = ip
        enqueue(Op.Write(Uuids.command, "exit".toByteArray()) {
            closeBluetooth()
            state = LinkState.Searching
            resume()
        })
    }

    private val gattCallback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            main.post {
                if (g !== gatt) return@post
                if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                    // Settings are longer than the default 20-byte payload; a bigger MTU saves round trips.
                    if (!g.requestMtu(247)) g.discoverServices()
                } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                    closeBluetooth()
                    if (state == LinkState.Setup || state == LinkState.BleConnecting) {
                        message = "З'єднання Bluetooth втрачено"
                        state = if (hasSavedDevice) LinkState.Searching else LinkState.Idle
                        resume()
                    }
                }
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            main.post { if (g === gatt) g.discoverServices() }
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            main.post {
                if (g !== gatt) return@post
                if (g.getService(Uuids.service) == null) {
                    closeBluetooth()
                    state = LinkState.Idle
                    message = "Це не PC Monitor або прошивка застара"
                    return@post
                }
                enqueue(Op.Subscribe(Uuids.status))
                enqueue(Op.Read(Uuids.config))
                enqueue(Op.Read(Uuids.status))
            }
        }

        override fun onCharacteristicRead(
            g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray, status: Int
        ) {
            val ok = status == BluetoothGatt.GATT_SUCCESS
            main.post { if (g === gatt) finishOp(ok, value) }
        }

        @Deprecated("Called instead of the overload above before Android 13")
        @Suppress("DEPRECATION")
        override fun onCharacteristicRead(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) return
            val value = characteristic.value?.clone() ?: ByteArray(0)
            val ok = status == BluetoothGatt.GATT_SUCCESS
            main.post { if (g === gatt) finishOp(ok, value) }
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            val ok = status == BluetoothGatt.GATT_SUCCESS
            main.post { if (g === gatt) finishOp(ok, null) }
        }

        override fun onDescriptorWrite(g: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            val ok = status == BluetoothGatt.GATT_SUCCESS
            main.post { if (g === gatt) finishOp(ok, null) }
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray) {
            main.post { if (g === gatt) statusChanged() }
        }

        @Deprecated("Called instead of the overload above before Android 13")
        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) return
            main.post { if (g === gatt) statusChanged() }
        }
    }

    /** A notification may be cut to the MTU, so it only triggers a full read. */
    private fun statusChanged() {
        if (queue.none { it is Op.Read && it.uuid == Uuids.status }) enqueue(Op.Read(Uuids.status))
    }

    // Android allows one GATT operation at a time.
    private fun enqueue(op: Op) {
        queue.addLast(op)
        pump()
    }

    @Suppress("DEPRECATION")
    private fun pump() {
        if (current != null) return
        val g = gatt ?: return
        val op = queue.removeFirstOrNull() ?: return
        val characteristic = g.getService(Uuids.service)?.getCharacteristic(op.uuid)
        val started = characteristic != null && when (op) {
            is Op.Read -> g.readCharacteristic(characteristic)
            is Op.Write ->
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    g.writeCharacteristic(
                        characteristic, op.data, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                    ) == BluetoothStatusCodes.SUCCESS
                } else {
                    characteristic.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                    characteristic.value = op.data
                    g.writeCharacteristic(characteristic)
                }
            is Op.Subscribe -> {
                g.setCharacteristicNotification(characteristic, true)
                val descriptor = characteristic.getDescriptor(Uuids.clientConfig)
                val enable = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                when {
                    descriptor == null -> false
                    Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU ->
                        g.writeDescriptor(descriptor, enable) == BluetoothStatusCodes.SUCCESS
                    else -> {
                        descriptor.value = enable
                        g.writeDescriptor(descriptor)
                    }
                }
            }
        }
        current = op
        if (started) main.postDelayed(opTimeout, 6_000) else finishOp(false, null)
    }

    private fun finishOp(ok: Boolean, value: ByteArray?) {
        main.removeCallbacks(opTimeout)
        val op = current ?: return
        current = null
        when (op) {
            is Op.Read -> if (ok && value != null) receivedOverBluetooth(op.uuid, String(value, Charsets.UTF_8))
            is Op.Write -> op.done(ok)
            is Op.Subscribe -> Unit
        }
        pump()
    }

    private fun receivedOverBluetooth(uuid: UUID, text: String) {
        when (uuid) {
            Uuids.config -> {
                config = parseLines(text)
                configVersion++
                if (state == LinkState.BleConnecting) {
                    main.removeCallbacks(connectTimeout)
                    state = LinkState.Setup
                }
            }
            Uuids.status -> {
                status = parseLines(text)
                if (wifiScanRunning && status["scan"] != scanSeqBefore) enqueue(Op.Read(Uuids.scan))
            }
            Uuids.scan -> {
                main.removeCallbacks(wifiScanTimeout)
                wifiScanRunning = false
                networks = parseNetworks(text)
            }
        }
    }

    // ====================== actions, over whichever link is up ======================

    /**
     * Sends the changed settings; the device applies and stores them at once.
     * [announce] shows "saved" afterwards; live controls such as sliders keep quiet.
     */
    fun save(changes: Map<String, String>, announce: Boolean = true) {
        if (changes.isEmpty()) return
        val lines = changes.map { "${it.key}=${it.value}" }
        if (overBluetooth) {
            // One attribute holds at most 512 bytes; longer sets go out as several writes.
            val chunks = mutableListOf<String>()
            for (line in lines) {
                val last = chunks.lastOrNull()
                if (last != null && (last + "\n" + line).toByteArray().size <= 480) chunks[chunks.size - 1] = last + "\n" + line
                else chunks.add(line)
            }
            var allOk = true
            chunks.forEachIndexed { index, chunk ->
                enqueue(Op.Write(Uuids.config, chunk.toByteArray()) { ok ->
                    allOk = allOk && ok
                    if (index == chunks.size - 1) {
                        if (allOk && announce) message = "Збережено" else if (!allOk) message = "Не вдалося зберегти"
                        // Give the device a moment to replace the written text with its settings.
                        main.postDelayed({ if (overBluetooth) enqueue(Op.Read(Uuids.config)) }, 400)
                    }
                })
            }
        } else if (state == LinkState.Ready) {
            scope.launch {
                val text = http("POST", "/config", lines.joinToString("\n"))
                if (text == null) {
                    message = "Не вдалося зберегти"
                } else {
                    config = parseLines(text)
                    configVersion++
                    if (announce) message = "Збережено"
                }
            }
        }
    }

    private fun command(text: String) {
        if (overBluetooth) {
            enqueue(Op.Write(Uuids.command, text.toByteArray()) {})
        } else if (state == LinkState.Ready) {
            // The reply is the device's fresh status, so the screen updates without waiting for the poll.
            scope.launch { http("POST", "/command", text)?.let { gotStatus(it) } }
        }
    }

    /** Shows a screen on the device: 0 clock, 1 PC telemetry, 2 Claude limits. */
    fun showScreen(index: Int) = command("screen=$index")

    private var previewValue = -1
    private var previewPosted = false
    private val previewTask = Runnable {
        previewPosted = false
        command("bri=$previewValue")
    }

    /** Tries a brightness while a slider is being dragged; not stored until [save]. */
    fun previewBrightness(percent: Int) {
        previewValue = percent
        if (previewPosted) return
        previewPosted = true
        main.postDelayed(previewTask, 120)
    }

    /** Asks the device which Wi-Fi networks it can see; the answer lands in [networks]. */
    fun scanWifi() {
        if (wifiScanRunning) return
        wifiScanRunning = true
        networks = null
        scanSeqBefore = status["scan"]
        command("scan")
        main.postDelayed(wifiScanTimeout, 15_000)
    }

    /** Tells the device to download a firmware image over its own Wi-Fi and restart into it. */
    fun updateFirmware(sha256: String, url: String) {
        message = "Пристрій оновлюється. Прогрес видно на його екрані."
        command("update=$sha256,$url")
    }

    fun reboot() {
        message = "Пристрій перезавантажується"
        command("reboot")
    }

    /** Drops the remembered device; setting it up again needs its Bluetooth setup mode. */
    fun forget() {
        pause()
        closeBluetooth()
        prefs.edit().clear().apply()
        deviceKey = ""
        deviceIp = ""
        deviceName = ""
        config = emptyMap()
        status = emptyMap()
        state = LinkState.Idle
    }

    /** Releases everything when the app is going away; the device stays remembered. */
    fun shutdown() {
        stopScan()
        closeBluetooth()
        main.removeCallbacks(previewTask)
        scope.cancel()
    }
}
