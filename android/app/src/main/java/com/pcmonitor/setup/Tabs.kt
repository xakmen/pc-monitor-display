package com.pcmonitor.setup

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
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
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowRight
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TimeInput
import androidx.compose.material3.rememberTimePickerState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.delay
import java.time.LocalTime
import kotlin.math.roundToInt

// ---------- control ----------

@Composable
fun ControlTab(link: DeviceLink) {
    val config = link.config
    val status = link.status
    val version = link.configVersion
    val pcOnline = status["pc"] == "1"
    val screen = status["screen"]?.toIntOrNull() ?: 0
    val night = config["night"] == "1"
    val nightFrom = config["nfrom"]?.toIntOrNull() ?: 23 * 60
    val nightTo = config["nto"]?.toIntOrNull() ?: 7 * 60
    val rotate = config["rot"]?.toIntOrNull() ?: 0
    // Sliders move freely and are stored when released.
    var brightness by remember(version) { mutableFloatStateOf(config["bri"]?.toFloatOrNull() ?: 100f) }
    var nightBrightness by remember(version) { mutableFloatStateOf(config["nbri"]?.toFloatOrNull() ?: 20f) }
    var timeField by remember { mutableStateOf<String?>(null) }
    val nightActive = night && status["bri"] != null && status["bri"] != config["bri"]
    val shownBrightness = if (nightActive) nightBrightness else brightness
    val phoneTime by produceState(LocalTime.now()) {
        while (true) {
            value = LocalTime.now()
            delay(5_000)
        }
    }

    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Column(
            Modifier.fillMaxWidth().padding(vertical = 8.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            ScreenPreview(
                screen = screen,
                diameter = 190.dp,
                brightness = shownBrightness / 100f,
                caption = when (screen) {
                    0 -> "%02d:%02d".format(phoneTime.hour, phoneTime.minute)
                    1 -> "ПК"
                    else -> "Fable"
                },
            )
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                if (status["wifi"] == "1") Chip("Wi-Fi", Green) else Chip("Немає Wi-Fi", Orange)
                if (pcOnline) Chip("ПК на зв'язку", Green) else Chip("ПК офлайн", MaterialTheme.colorScheme.onSurfaceVariant)
                when (status["alert"]) {
                    "3" -> Chip("Тривога", Red)
                    "1", "2" -> Chip("Загроза", Orange)
                }
            }
        }

        Panel("Екран") {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                ScreenOption(0, "Годинник", screen == 0, true, Modifier.weight(1f)) { link.showScreen(0) }
                ScreenOption(1, "Телеметрія", screen == 1, pcOnline, Modifier.weight(1f)) { link.showScreen(1) }
                ScreenOption(2, "Ліміти", screen == 2, pcOnline, Modifier.weight(1f)) { link.showScreen(2) }
            }
            if (!pcOnline) {
                Text(
                    "Екрани ПК доступні, коли комп'ютер на зв'язку.",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
            Text("Автозміна телеметрії та лімітів", style = MaterialTheme.typography.bodyMedium)
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                rotateOptions.forEach { (seconds, label) ->
                    FilterChip(
                        selected = rotate == seconds,
                        onClick = { link.save(mapOf("rot" to seconds.toString()), announce = false) },
                        label = { Text(label) },
                    )
                }
            }
        }

        Panel("Яскравість") {
            SliderRow(
                label = "Удень",
                value = brightness,
                onChange = {
                    brightness = it
                    link.previewBrightness(it.roundToInt())
                },
                onDone = { link.save(mapOf("bri" to brightness.roundToInt().toString()), announce = false) },
            )
            if (nightActive) {
                Text("Зараз діє нічний рівень.", style = MaterialTheme.typography.bodySmall, color = Orange)
            }
            HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("Нічний режим", style = MaterialTheme.typography.bodyLarge)
                    Text(
                        "Тьмяніший екран за розкладом",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                Switch(
                    checked = night,
                    onCheckedChange = { link.save(mapOf("night" to if (it) "1" else "0"), announce = false) },
                )
            }
            if (night) {
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    OutlinedButton(onClick = { timeField = "nfrom" }, modifier = Modifier.weight(1f)) {
                        Text("З ${clockText(nightFrom)}")
                    }
                    OutlinedButton(onClick = { timeField = "nto" }, modifier = Modifier.weight(1f)) {
                        Text("До ${clockText(nightTo)}")
                    }
                }
                SliderRow(
                    label = "Уночі",
                    value = nightBrightness,
                    onChange = { nightBrightness = it },
                    onDone = { link.save(mapOf("nbri" to nightBrightness.roundToInt().toString()), announce = false) },
                )
            }
            Text(
                "Підсвітка дисплея не керується, тому затемнюються самі кольори на екрані.",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }

    timeField?.let { key ->
        TimeDialog(
            title = if (key == "nfrom") "Початок ночі" else "Кінець ночі",
            minutes = if (key == "nfrom") nightFrom else nightTo,
            onDismiss = { timeField = null },
            onPick = {
                link.save(mapOf(key to it.toString()), announce = false)
                timeField = null
            },
        )
    }
}

@Composable
private fun ScreenOption(index: Int, label: String, selected: Boolean, enabled: Boolean, modifier: Modifier, onClick: () -> Unit) {
    Surface(
        modifier = modifier.alpha(if (enabled) 1f else 0.4f).clickable(enabled = enabled, onClick = onClick),
        shape = RoundedCornerShape(16.dp),
        color = if (selected) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surfaceContainerHigh,
        border = if (selected) BorderStroke(1.5.dp, MaterialTheme.colorScheme.primary) else null,
    ) {
        Column(
            Modifier.padding(vertical = 12.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            ScreenPreview(index, 56.dp)
            Text(label, style = MaterialTheme.typography.labelMedium, maxLines = 1)
        }
    }
}

@Composable
private fun SliderRow(label: String, value: Float, onChange: (Float) -> Unit, onDone: () -> Unit) {
    Column {
        Row {
            Text(label, modifier = Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge)
            Text("${value.roundToInt()}%", color = MaterialTheme.colorScheme.primary, fontWeight = FontWeight.SemiBold)
        }
        Slider(value = value, onValueChange = onChange, onValueChangeFinished = onDone, valueRange = 5f..100f)
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun TimeDialog(title: String, minutes: Int, onDismiss: () -> Unit, onPick: (Int) -> Unit) {
    val state = rememberTimePickerState(initialHour = minutes / 60, initialMinute = minutes % 60, is24Hour = true)
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = { Box(Modifier.fillMaxWidth(), contentAlignment = Alignment.Center) { TimeInput(state = state) } },
        confirmButton = { TextButton(onClick = { onPick(state.hour * 60 + state.minute) }) { Text("Готово") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Скасувати") } },
    )
}

// ---------- settings ----------

@Composable
fun SettingsTab(link: DeviceLink) {
    val config = link.config
    val status = link.status
    var editor by remember { mutableStateOf<String?>(null) }
    val muted = MaterialTheme.colorScheme.onSurfaceVariant

    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        SettingRow(
            title = "Wi-Fi",
            value = config["ssid"].orEmpty().ifEmpty { "Не налаштовано" },
            note = if (status["wifi"] == "1") "Підключено · ${status["ip"].orEmpty()}" else "Не підключено",
            noteColor = if (status["wifi"] == "1") Green else Orange,
        ) { editor = "wifi" }
        SettingRow(
            title = "Повітряна тривога",
            value = regions.firstOrNull { it.uid == config["auid"] }?.name ?: "UID ${config["auid"].orEmpty()}",
            note = when {
                config["atok_set"] != "1" -> "Вимкнено: немає токена"
                status["alert"] == "-1" -> "Немає відповіді від сервісу"
                status["alert"] == "0" -> "Працює · тривоги немає"
                else -> "Працює · тривога або загроза"
            },
            noteColor = when {
                config["atok_set"] != "1" -> muted
                status["alert"] == "-1" -> Orange
                status["alert"] == "0" -> Green
                else -> Red
            },
        ) { editor = "alerts" }
        SettingRow(
            title = "Погода",
            value = "${config["lat"].orEmpty()}, ${config["lon"].orEmpty()}",
            note = if (status["weather"] == "1") "Зараз ${status["temp"].orEmpty()} °C" else "Немає даних",
            noteColor = if (status["weather"] == "1") Green else muted,
        ) { editor = "weather" }
        SettingRow(
            title = "Часовий пояс",
            value = timezones.firstOrNull { it.first == config["tz"] }?.second ?: config["tz"].orEmpty(),
            note = if (status["time"] == "1") "Час синхронізовано" else "Очікує синхронізації",
            noteColor = if (status["time"] == "1") Green else muted,
        ) { editor = "time" }
    }

    when (editor) {
        "wifi" -> WifiEditor(link) { editor = null }
        "alerts" -> AlertsEditor(link) { editor = null }
        "weather" -> WeatherEditor(link) { editor = null }
        "time" -> TimeEditor(link) { editor = null }
    }
}

@Composable
private fun SettingRow(title: String, value: String, note: String, noteColor: Color, onClick: () -> Unit) {
    Surface(
        modifier = Modifier.fillMaxWidth().clickable(onClick = onClick),
        shape = RoundedCornerShape(20.dp),
        color = MaterialTheme.colorScheme.surfaceVariant,
    ) {
        Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(title, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Text(value, style = MaterialTheme.typography.titleMedium, maxLines = 1)
                Text(note, style = MaterialTheme.typography.bodySmall, color = noteColor)
            }
            Icon(
                Icons.AutoMirrored.Filled.KeyboardArrowRight,
                contentDescription = "Змінити",
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun EditorDialog(
    title: String,
    canSave: Boolean,
    onSave: () -> Unit,
    onClose: () -> Unit,
    content: @Composable () -> Unit,
) {
    AlertDialog(
        onDismissRequest = onClose,
        title = { Text(title) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                content()
            }
        },
        confirmButton = {
            TextButton(
                enabled = canSave,
                onClick = {
                    onSave()
                    onClose()
                },
            ) { Text("Зберегти") }
        },
        dismissButton = { TextButton(onClick = onClose) { Text("Скасувати") } },
    )
}

@Composable
fun WifiEditor(link: DeviceLink, onClose: () -> Unit) {
    val config = link.config
    val passwordSaved = config["pass_set"] == "1"
    var ssid by remember { mutableStateOf(config["ssid"].orEmpty()) }
    var password by remember { mutableStateOf("") }
    var clearPassword by remember { mutableStateOf(false) }
    var showNetworks by remember { mutableStateOf(false) }
    val passwordValid = password.isEmpty() || password.length in 8..63
    val changes = buildMap {
        if (ssid != config["ssid"].orEmpty()) put("ssid", ssid)
        if (password.isNotEmpty()) put("pass", password) else if (clearPassword && passwordSaved) put("pass", "")
    }
    EditorDialog(
        title = "Wi-Fi",
        canSave = changes.isNotEmpty() && passwordValid && ssid.isNotEmpty() && ssid.toByteArray().size <= 32,
        onSave = { link.save(changes) },
        onClose = onClose,
    ) {
        OutlinedTextField(
            value = ssid,
            onValueChange = { ssid = it },
            label = { Text("Назва мережі") },
            singleLine = true,
            supportingText = { Text("Лише мережі 2,4 ГГц") },
            modifier = Modifier.fillMaxWidth(),
        )
        TextButton(onClick = {
            showNetworks = true
            link.scanWifi()
        }) { Text("Обрати зі знайдених мереж") }
        if (clearPassword) {
            Text("Відкрита мережа: збережений пароль буде видалено.", color = Orange, style = MaterialTheme.typography.bodySmall)
        } else {
            SecretField(password, { password = it }, "Пароль", passwordSaved, if (passwordValid) null else "Від 8 до 63 символів")
        }
    }
    if (showNetworks) {
        NetworksDialog(
            networks = link.networks,
            onRescan = { link.scanWifi() },
            onDismiss = { showNetworks = false },
            onPick = { network ->
                ssid = network.ssid
                password = ""
                clearPassword = !network.secured
                showNetworks = false
            },
        )
    }
}

@Composable
private fun NetworksDialog(
    networks: List<WifiNetwork>?,
    onRescan: () -> Unit,
    onDismiss: () -> Unit,
    onPick: (WifiNetwork) -> Unit,
) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Мережі, які бачить пристрій") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                when {
                    networks == null -> Row(verticalAlignment = Alignment.CenterVertically) {
                        CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                        Spacer(Modifier.width(12.dp))
                        Text("Пристрій шукає мережі…")
                    }
                    networks.isEmpty() -> Text("Мереж не знайдено")
                    else -> networks.forEachIndexed { index, network ->
                        if (index > 0) HorizontalDivider()
                        Row(
                            Modifier.fillMaxWidth().clickable { onPick(network) }.padding(vertical = 12.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Text(network.ssid, modifier = Modifier.weight(1f))
                            if (network.secured) {
                                Icon(Icons.Filled.Lock, contentDescription = "Захищена", modifier = Modifier.size(16.dp))
                                Spacer(Modifier.width(8.dp))
                            }
                            Text("${network.rssi} dBm", color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                }
            }
        },
        confirmButton = { TextButton(onClick = onDismiss) { Text("Закрити") } },
        dismissButton = { if (networks != null) TextButton(onClick = onRescan) { Text("Шукати знову") } },
    )
}

@Composable
private fun AlertsEditor(link: DeviceLink, onClose: () -> Unit) {
    val config = link.config
    val tokenSaved = config["atok_set"] == "1"
    var regionUid by remember { mutableStateOf(config["auid"].orEmpty()) }
    var token by remember { mutableStateOf("") }
    var clearToken by remember { mutableStateOf(false) }
    val tokenValid = token.all { it.isLetterOrDigit() || it in "-_." } && token.length <= 96
    val changes = buildMap {
        if (regionUid != config["auid"].orEmpty()) put("auid", regionUid)
        if (token.isNotEmpty()) put("atok", token.trim()) else if (clearToken && tokenSaved) put("atok", "")
    }
    EditorDialog("Повітряна тривога", changes.isNotEmpty() && tokenValid, { link.save(changes) }, onClose) {
        Dropdown(
            label = "Регіон",
            options = regions.map { it.uid to it.name },
            selected = regionUid,
            fallback = if (regionUid.isEmpty()) "" else "Інший (UID $regionUid)",
            onSelect = { regionUid = it },
        )
        if (clearToken) {
            Text("Токен буде видалено, тривоги вимкнуться.", color = Orange, style = MaterialTheme.typography.bodySmall)
        } else {
            SecretField(token, { token = it }, "Токен alerts.in.ua", tokenSaved, if (tokenValid) null else "Лише латинські літери та цифри")
        }
        if (tokenSaved && !clearToken) {
            TextButton(onClick = {
                clearToken = true
                token = ""
            }) { Text("Видалити токен") }
        } else if (!tokenSaved) {
            Text(
                "Токен видають на devs.alerts.in.ua. Без нього тривоги вимкнено.",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

private val coordinatePattern = Regex("""-?\d{1,3}(\.\d{1,6})?""")

@Composable
private fun WeatherEditor(link: DeviceLink, onClose: () -> Unit) {
    val config = link.config
    var latitude by remember { mutableStateOf(config["lat"].orEmpty()) }
    var longitude by remember { mutableStateOf(config["lon"].orEmpty()) }
    val lat = latitude.trim().replace(',', '.')
    val lon = longitude.trim().replace(',', '.')
    val changes = buildMap {
        if (lat != config["lat"].orEmpty()) put("lat", lat)
        if (lon != config["lon"].orEmpty()) put("lon", lon)
    }
    val valid = coordinatePattern.matches(lat) && coordinatePattern.matches(lon)
    EditorDialog("Погода", changes.isNotEmpty() && valid, { link.save(changes) }, onClose) {
        Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            OutlinedTextField(
                value = latitude,
                onValueChange = { latitude = it },
                label = { Text("Широта") },
                singleLine = true,
                isError = !coordinatePattern.matches(lat),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                modifier = Modifier.weight(1f),
            )
            OutlinedTextField(
                value = longitude,
                onValueChange = { longitude = it },
                label = { Text("Довгота") },
                singleLine = true,
                isError = !coordinatePattern.matches(lon),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                modifier = Modifier.weight(1f),
            )
        }
        regions.firstOrNull { it.uid == config["auid"] }?.let { region ->
            TextButton(onClick = {
                latitude = region.lat
                longitude = region.lon
            }) { Text("Взяти координати: ${region.centre}") }
        }
        Spacer(Modifier.height(4.dp))
    }
}

@Composable
private fun TimeEditor(link: DeviceLink, onClose: () -> Unit) {
    val config = link.config
    var timezone by remember { mutableStateOf(config["tz"].orEmpty()) }
    val changes = if (timezone != config["tz"].orEmpty()) mapOf("tz" to timezone) else emptyMap()
    EditorDialog("Часовий пояс", changes.isNotEmpty(), { link.save(changes) }, onClose) {
        Dropdown("Часовий пояс", timezones, timezone, timezone) { timezone = it }
    }
}

// ---------- device ----------

@Composable
fun DeviceTab(link: DeviceLink, updater: Updater) {
    val status = link.status
    var confirmForget by remember { mutableStateOf(false) }
    var confirmFirmware by remember { mutableStateOf(false) }
    val release = updater.release
    val firmwareUpdate = updater.firmwareUpdateAvailable(status["fw"])
    val muted = MaterialTheme.colorScheme.onSurfaceVariant

    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Panel("Стан") {
            if (status["wifi"] == "1") {
                InfoRow("Wi-Fi", "${status["ip"].orEmpty()} · ${status["rssi"].orEmpty()} dBm", Green)
            } else {
                InfoRow("Wi-Fi", "не підключено", Orange)
            }
            if (status["time"] == "1") InfoRow("Час", "синхронізовано", Green) else InfoRow("Час", "очікує", muted)
            if (status["weather"] == "1") {
                InfoRow("Погода", "${status["temp"].orEmpty()} °C", Green)
            } else {
                InfoRow("Погода", "немає даних", muted)
            }
            when (status["alert"]) {
                "-2" -> InfoRow("Тривоги", "вимкнено", muted)
                "0" -> InfoRow("Тривоги", "немає тривоги", Green)
                "1" -> InfoRow("Тривоги", "загроза", Orange)
                "2" -> InfoRow("Тривоги", "часткова тривога", Orange)
                "3" -> InfoRow("Тривоги", "ТРИВОГА", Red)
                else -> InfoRow("Тривоги", "немає даних", muted)
            }
            if (status["pc"] == "1") InfoRow("Комп'ютер", "на зв'язку", Green) else InfoRow("Комп'ютер", "немає даних", muted)
        }
        Panel("Пристрій") {
            InfoRow("Ім'я", link.deviceName, MaterialTheme.colorScheme.onSurface)
            InfoRow("Адреса", link.deviceIp, MaterialTheme.colorScheme.onSurface)
            InfoRow("Прошивка", status["fw"] ?: "—", MaterialTheme.colorScheme.onSurface)
            status["heap"]?.toIntOrNull()?.let {
                InfoRow("Вільна пам'ять", "${it / 1024} КБ (мінімум)", if (it < 30_000) Orange else MaterialTheme.colorScheme.onSurface)
            }
        }
        Panel("Оновлення") {
            InfoRow("Додаток", updater.appVersion, MaterialTheme.colorScheme.onSurface)
            InfoRow("Прошивка", status["fw"] ?: "—", MaterialTheme.colorScheme.onSurface)
            InfoRow(
                "На GitHub",
                when {
                    updater.checking -> "перевіряю…"
                    release == null -> "невідомо"
                    else -> release.version
                },
                if (updater.appUpdateAvailable || firmwareUpdate) Cyan else muted,
            )
            if (updater.appUpdateAvailable) {
                Button(onClick = { updater.installAppUpdate() }, modifier = Modifier.fillMaxWidth()) {
                    Text("Оновити додаток до ${release?.version}")
                }
            }
            if (firmwareUpdate) {
                Button(
                    onClick = { confirmFirmware = true },
                    enabled = status["wifi"] == "1",
                    modifier = Modifier.fillMaxWidth(),
                ) { Text("Оновити прошивку до ${release?.version}") }
                if (status["wifi"] != "1") {
                    Text("Пристрій качає прошивку сам, тому йому потрібен Wi-Fi.", style = MaterialTheme.typography.bodySmall, color = Orange)
                }
            }
            if (release != null && !updater.appUpdateAvailable && !firmwareUpdate) {
                Text("Усе актуальне.", style = MaterialTheme.typography.bodySmall, color = muted)
            }
            TextButton(onClick = { updater.check() }, enabled = !updater.checking) { Text("Перевірити зараз") }
        }
        OutlinedButton(onClick = { link.reboot() }, modifier = Modifier.fillMaxWidth()) { Text("Перезавантажити пристрій") }
        TextButton(onClick = { confirmForget = true }, modifier = Modifier.fillMaxWidth()) {
            Text("Забути пристрій", color = Red)
        }
        Text(
            "Керування йде через Wi-Fi: телефон і пристрій мають бути в одній мережі. " +
                "Щоб перенести пристрій в іншу мережу без доступу до старої, затисніть його кнопку на 2 секунди " +
                "і налаштуйте заново через Bluetooth.",
            style = MaterialTheme.typography.bodySmall,
            color = muted,
        )
    }

    if (confirmFirmware && release?.firmwareUrl != null && release.firmwareSha256 != null) {
        AlertDialog(
            onDismissRequest = { confirmFirmware = false },
            title = { Text("Оновити прошивку?") },
            text = {
                Text(
                    "Пристрій завантажить версію ${release.version} через Wi-Fi і перезапуститься. " +
                        "Це триває близько хвилини; не вимикайте його. Bluetooth на цей час зникне."
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    confirmFirmware = false
                    link.updateFirmware(release.firmwareSha256, release.firmwareUrl)
                }) { Text("Оновити") }
            },
            dismissButton = { TextButton(onClick = { confirmFirmware = false }) { Text("Скасувати") } },
        )
    }

    if (confirmForget) {
        AlertDialog(
            onDismissRequest = { confirmForget = false },
            title = { Text("Забути пристрій?") },
            text = { Text("Додаток забуде цей пристрій. Щоб підключитися знову, затисніть кнопку на пристрої й пройдіть налаштування через Bluetooth.") },
            confirmButton = {
                TextButton(onClick = {
                    confirmForget = false
                    link.forget()
                }) { Text("Забути", color = Red) }
            },
            dismissButton = { TextButton(onClick = { confirmForget = false }) { Text("Скасувати") } },
        )
    }
}

@Composable
private fun InfoRow(label: String, value: String, color: Color) {
    Row {
        Text(label, modifier = Modifier.width(130.dp), color = MaterialTheme.colorScheme.onSurfaceVariant)
        Text(value, color = color)
    }
}
