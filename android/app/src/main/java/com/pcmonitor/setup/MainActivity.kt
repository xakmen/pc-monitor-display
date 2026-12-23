package com.pcmonitor.setup

import android.Manifest
import android.app.Application
import android.bluetooth.BluetoothAdapter
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel

/** Keeps the Bluetooth link alive across screen rotations. */
class MainViewModel(app: Application) : AndroidViewModel(app) {
    val link = DeviceLink(app)
    val updater = Updater(app)

    override fun onCleared() {
        link.shutdown()
        updater.shutdown()
    }
}

class MainActivity : ComponentActivity() {
    private val model: MainViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            MaterialTheme(colorScheme = appColors) { App(model.link, model.updater) }
        }
    }

    // The device is polled only while the app is on screen.
    override fun onStart() {
        super.onStart()
        model.link.resume()
    }

    override fun onStop() {
        super.onStop()
        model.link.pause()
    }
}

private val requiredPermissions: Array<String> =
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
    } else {
        arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
    }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun App(link: DeviceLink, updater: Updater) {
    val context = LocalContext.current
    var granted by remember {
        mutableStateOf(requiredPermissions.all { context.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED })
    }
    val permissionLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { result ->
        granted = result.values.all { it }
    }
    var bluetoothOn by remember { mutableStateOf(false) }
    val enableLauncher = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        bluetoothOn = link.bluetoothEnabled
    }
    LaunchedEffect(granted) { if (granted) bluetoothOn = link.bluetoothEnabled }
    // One look at GitHub per launch; a newer app version is offered right away.
    var offerAppUpdate by remember { mutableStateOf(true) }
    LaunchedEffect(Unit) { updater.check() }
    LaunchedEffect(updater.error) {
        updater.error?.let {
            link.message = it
            updater.error = null
        }
    }
    val snackbar = remember { SnackbarHostState() }
    LaunchedEffect(link.message) {
        // Cleared only after it was shown: clearing first would restart this effect and cancel it.
        link.message?.let {
            snackbar.showSnackbar(it)
            link.message = null
        }
    }
    var tab by rememberSaveable { mutableIntStateOf(0) }
    val ready = link.state == LinkState.Ready

    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Column {
                        Text(if (link.state == LinkState.Idle) "PC Monitor" else link.deviceName, fontWeight = FontWeight.SemiBold)
                        if (link.state != LinkState.Idle) {
                            Text(
                                when (link.state) {
                                    LinkState.Ready -> "Підключено через Wi-Fi"
                                    LinkState.Searching -> "Пошук у мережі…"
                                    else -> "Налаштування через Bluetooth"
                                },
                                style = MaterialTheme.typography.labelMedium,
                                color = if (ready) Green else MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                },
            )
        },
        bottomBar = {
            if (ready) {
                NavigationBar {
                    NavigationBarItem(tab == 0, { tab = 0 }, { Icon(Icons.Filled.Home, null) }, label = { Text("Керування") })
                    NavigationBarItem(tab == 1, { tab = 1 }, { Icon(Icons.Filled.Settings, null) }, label = { Text("Налаштування") })
                    NavigationBarItem(tab == 2, { tab = 2 }, { Icon(Icons.Filled.Info, null) }, label = { Text("Пристрій") })
                }
            }
        },
        snackbarHost = { SnackbarHost(snackbar) },
    ) { padding ->
        Box(Modifier.padding(padding).fillMaxSize()) {
            when {
                ready -> when (tab) {
                    0 -> ControlTab(link)
                    1 -> SettingsTab(link)
                    else -> DeviceTab(link, updater)
                }
                // Everyday use goes over Wi-Fi; Bluetooth and its permissions matter only for setup.
                link.state == LinkState.Searching -> WaitingScreen(link)
                !granted -> Notice(
                    title = "Потрібен доступ до Bluetooth",
                    text = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                        "Перше налаштування пристрою йде через Bluetooth. Далі додаток працює через Wi-Fi."
                    } else {
                        "Перше налаштування йде через Bluetooth, а на цій версії Android його пошук вимагає " +
                            "дозволу на геодані. Місцезнаходження додаток не використовує."
                    },
                    button = "Надати доступ",
                ) { permissionLauncher.launch(requiredPermissions) }
                !bluetoothOn -> Notice(
                    title = "Bluetooth вимкнено",
                    text = "Увімкніть Bluetooth, щоб налаштувати пристрій.",
                    button = "Увімкнути",
                ) { enableLauncher.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE)) }
                link.state == LinkState.Idle -> ScanScreen(link)
                link.state == LinkState.Setup -> SetupScreen(link)
                else -> Column(
                    Modifier.fillMaxSize(),
                    verticalArrangement = Arrangement.Center,
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    CircularProgressIndicator()
                    Spacer(Modifier.height(16.dp))
                    Text("Підключення через Bluetooth…")
                }
            }
        }
    }

    if (offerAppUpdate && updater.appUpdateAvailable) {
        AlertDialog(
            onDismissRequest = { offerAppUpdate = false },
            title = { Text("Нова версія додатка") },
            text = { Text("Доступна версія ${updater.release?.version}, у вас ${updater.appVersion}.") },
            confirmButton = {
                TextButton(onClick = {
                    offerAppUpdate = false
                    updater.installAppUpdate()
                }) { Text("Оновити") }
            },
            dismissButton = { TextButton(onClick = { offerAppUpdate = false }) { Text("Пізніше") } },
        )
    }
    updater.downloadProgress?.let { progress ->
        AlertDialog(
            onDismissRequest = {},
            title = { Text("Завантаження оновлення") },
            text = { LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth()) },
            confirmButton = {},
        )
    }
}

@Composable
private fun Notice(title: String, text: String, button: String, onClick: () -> Unit) {
    Column(
        Modifier.fillMaxSize().padding(32.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(title, style = MaterialTheme.typography.titleLarge, textAlign = TextAlign.Center)
        Spacer(Modifier.height(12.dp))
        Text(text, color = MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center)
        Spacer(Modifier.height(24.dp))
        Button(onClick = onClick) { Text(button) }
    }
}

/** Shown while the remembered device does not answer on the network. */
@Composable
private fun WaitingScreen(link: DeviceLink) {
    Column(
        Modifier.fillMaxSize().padding(32.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Box(contentAlignment = Alignment.Center) {
            ScreenPreview(screen = 0, diameter = 160.dp, brightness = 0.3f)
            CircularProgressIndicator(Modifier.size(44.dp), strokeWidth = 3.dp)
        }
        Spacer(Modifier.height(28.dp))
        Text("Шукаю пристрій у мережі…", style = MaterialTheme.typography.titleLarge, textAlign = TextAlign.Center)
        Spacer(Modifier.height(10.dp))
        Text(
            "Він має бути ввімкнений, а телефон — у тій самій Wi-Fi мережі. Підключення відновиться само.",
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(24.dp))
        TextButton(onClick = { link.forget() }) { Text("Налаштувати заново через Bluetooth") }
    }
}

/** First-time setup over Bluetooth: get the device onto Wi-Fi, then switch to the network. */
@Composable
private fun SetupScreen(link: DeviceLink) {
    val status = link.status
    val online = status["wifi"] == "1"
    var editWifi by remember { mutableStateOf(false) }
    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Panel("Wi-Fi пристрою") {
            Text(link.config["ssid"].orEmpty().ifEmpty { "Мережу не задано" }, style = MaterialTheme.typography.titleMedium)
            if (online) {
                Text("Підключено · ${status["ip"].orEmpty()}", color = Green)
            } else {
                Text("Не підключено", color = Orange)
            }
            Button(onClick = { editWifi = true }, modifier = Modifier.fillMaxWidth()) {
                Text(if (online) "Змінити мережу" else "Налаштувати Wi-Fi")
            }
        }
        Text(
            "Коли пристрій підключиться до Wi-Fi, натисніть «Готово»: Bluetooth на ньому вимкнеться, " +
                "а додаток далі працюватиме через мережу. Телефон має бути в тій самій мережі.",
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Button(onClick = { link.finishSetup() }, enabled = online, modifier = Modifier.fillMaxWidth()) { Text("Готово") }
        TextButton(onClick = { link.cancelSetup() }, modifier = Modifier.fillMaxWidth()) { Text("Скасувати") }
    }
    if (editWifi) WifiEditor(link) { editWifi = false }
}

@Composable
private fun ScanScreen(link: DeviceLink) {
    LaunchedEffect(Unit) { link.startScan() }
    DisposableEffect(Unit) { onDispose { link.stopScan() } }

    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Panel {
            Text("Підключення", style = MaterialTheme.typography.titleMedium)
            Text(
                "Затисніть кнопку на пристрої на 2 секунди, поки на екрані не з'явиться «НАЛАШТУВАННЯ», " +
                    "і оберіть його нижче. Це потрібно лише раз: далі додаток працює через Wi-Fi.",
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Пристрої поруч", style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
            if (link.scanning) {
                CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
            } else {
                TextButton(onClick = { link.startScan() }) { Text("Шукати знову") }
            }
        }
        if (link.found.isEmpty()) {
            Text(
                if (link.scanning) "Шукаю…" else "Нічого не знайдено. Перевірте, що на пристрої відкрито «НАЛАШТУВАННЯ».",
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        link.found.forEach { device ->
            Surface(
                modifier = Modifier.fillMaxWidth().clickable { link.connect(device) },
                shape = RoundedCornerShape(20.dp),
                color = MaterialTheme.colorScheme.surfaceVariant,
            ) {
                Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                    ScreenPreview(screen = 1, diameter = 44.dp)
                    Column(Modifier.weight(1f)) {
                        Text(device.name, fontWeight = FontWeight.SemiBold)
                        Text(device.address, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    Text("${device.rssi} dBm", color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
        }
    }
}
