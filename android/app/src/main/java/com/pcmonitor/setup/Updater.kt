package com.pcmonitor.setup

import android.content.Context
import android.content.Intent
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.FileProvider
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL

/** Where releases are published: one GitHub release per version, holding the APK and the firmware. */
private const val LATEST_RELEASE = "https://api.github.com/repos/xakmen/pc-monitor-display/releases/latest"
private const val APK_ASSET = "pc-monitor.apk"
private const val FIRMWARE_ASSET = "firmware.bin"

/** The newest published release. A URL is null when the release lacks that file. */
data class Release(
    val version: String,
    val apkUrl: String?,
    val firmwareUrl: String?,
    val firmwareSha256: String?,
)

/** True when dotted version [candidate] is higher than [current] ("1.10.0" > "1.9.3"). */
fun isNewer(candidate: String, current: String): Boolean {
    val a = candidate.split('.').map { it.toIntOrNull() ?: 0 }
    val b = current.split('.').map { it.toIntOrNull() ?: 0 }
    for (i in 0 until maxOf(a.size, b.size)) {
        val x = a.getOrElse(i) { 0 }
        val y = b.getOrElse(i) { 0 }
        if (x != y) return x > y
    }
    return false
}

/** Looks for new releases on GitHub and installs the app's own update. */
class Updater(private val context: Context) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)

    val appVersion: String =
        context.packageManager.getPackageInfo(context.packageName, 0).versionName.orEmpty()
    var release by mutableStateOf<Release?>(null)
        private set
    var checking by mutableStateOf(false)
        private set

    /** 0..1 while the APK is downloading, otherwise null. */
    var downloadProgress by mutableStateOf<Float?>(null)
        private set
    var error by mutableStateOf<String?>(null)

    val appUpdateAvailable: Boolean
        get() = release?.let { it.apkUrl != null && isNewer(it.version, appVersion) } == true

    fun firmwareUpdateAvailable(deviceVersion: String?): Boolean =
        deviceVersion != null &&
            release?.let { it.firmwareUrl != null && it.firmwareSha256 != null && isNewer(it.version, deviceVersion) } == true

    fun check() {
        if (checking) return
        checking = true
        scope.launch {
            try {
                release = withContext(Dispatchers.IO) { fetchRelease() }
            } catch (e: Exception) {
                error = "Не вдалося перевірити оновлення"
            }
            checking = false
        }
    }

    private fun fetchRelease(): Release {
        val connection = URL(LATEST_RELEASE).openConnection() as HttpURLConnection
        connection.setRequestProperty("Accept", "application/vnd.github+json")
        connection.connectTimeout = 10_000
        connection.readTimeout = 10_000
        try {
            val json = JSONObject(connection.inputStream.bufferedReader().readText())
            val assets = json.getJSONArray("assets")
            var apk: String? = null
            var firmware: String? = null
            var sha: String? = null
            for (i in 0 until assets.length()) {
                val asset = assets.getJSONObject(i)
                when (asset.getString("name")) {
                    APK_ASSET -> apk = asset.getString("browser_download_url")
                    FIRMWARE_ASSET -> {
                        firmware = asset.getString("browser_download_url")
                        // GitHub reports "sha256:<hex>" for every uploaded file.
                        sha = asset.optString("digest").removePrefix("sha256:").takeIf { it.length == 64 }
                    }
                }
            }
            // The release script also writes the hash into the notes, in case `digest` is missing.
            if (sha == null) {
                sha = Regex("firmware-sha256: ([0-9a-fA-F]{64})").find(json.optString("body"))?.groupValues?.get(1)
            }
            return Release(json.getString("tag_name").removePrefix("v"), apk, firmware, sha)
        } finally {
            connection.disconnect()
        }
    }

    /** Downloads the new APK and hands it to Android's installer, which asks the user to confirm. */
    fun installAppUpdate() {
        val url = release?.apkUrl ?: return
        if (downloadProgress != null) return
        downloadProgress = 0f
        scope.launch {
            try {
                val file = withContext(Dispatchers.IO) { download(url) }
                val uri = FileProvider.getUriForFile(context, "${context.packageName}.files", file)
                context.startActivity(
                    Intent(Intent.ACTION_VIEW)
                        .setDataAndType(uri, "application/vnd.android.package-archive")
                        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
                )
            } catch (e: Exception) {
                error = "Не вдалося завантажити оновлення"
            }
            downloadProgress = null
        }
    }

    private suspend fun download(url: String): File {
        val directory = File(context.cacheDir, "updates").apply { mkdirs() }
        val file = File(directory, APK_ASSET)
        val connection = URL(url).openConnection() as HttpURLConnection
        connection.connectTimeout = 15_000
        connection.readTimeout = 15_000
        try {
            val total = connection.contentLengthLong
            connection.inputStream.use { input ->
                file.outputStream().use { output ->
                    val buffer = ByteArray(64 * 1024)
                    var done = 0L
                    while (true) {
                        val read = input.read(buffer)
                        if (read < 0) break
                        output.write(buffer, 0, read)
                        done += read
                        if (total > 0) withContext(Dispatchers.Main) { downloadProgress = done.toFloat() / total }
                    }
                }
            }
        } finally {
            connection.disconnect()
        }
        return file
    }

    fun shutdown() = scope.cancel()
}
