package com.pcmonitor.setup

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExposedDropdownMenuBox
import androidx.compose.material3.ExposedDropdownMenuDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.MenuAnchorType
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// Colours follow the device's own palette, so the app and the gadget read as one thing.
val Cyan = Color(0xFF3BBEFF)
val Green = Color(0xFF3DD27C)
val Violet = Color(0xFFB07CFF)
val Clay = Color(0xFFD97757)
val Orange = Color(0xFFFFA64D)
val Red = Color(0xFFFF5C6C)
val Track = Color(0xFF263039)

val appColors = darkColorScheme(
    primary = Cyan,
    onPrimary = Color(0xFF00243A),
    primaryContainer = Color(0xFF0E3A52),
    onPrimaryContainer = Color(0xFFCDEBFF),
    secondary = Green,
    secondaryContainer = Color(0xFF16303A),
    onSecondaryContainer = Color(0xFFCDEBFF),
    background = Color(0xFF0B0F14),
    onBackground = Color(0xFFE6EBF0),
    surface = Color(0xFF0B0F14),
    onSurface = Color(0xFFE6EBF0),
    surfaceVariant = Color(0xFF151B23),
    onSurfaceVariant = Color(0xFF93A0AD),
    surfaceContainer = Color(0xFF11161D),
    surfaceContainerLow = Color(0xFF11161D),
    surfaceContainerHigh = Color(0xFF1A212A),
    surfaceContainerHighest = Color(0xFF1A212A),
    outline = Color(0xFF3A4652),
    outlineVariant = Color(0xFF232C36),
    error = Red,
)

/** A titled block of related controls. */
@Composable
fun Panel(title: String? = null, modifier: Modifier = Modifier, content: @Composable ColumnScope.() -> Unit) {
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = RoundedCornerShape(20.dp),
        color = MaterialTheme.colorScheme.surfaceVariant,
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            if (title != null) {
                Text(
                    title.uppercase(),
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    letterSpacing = 1.sp,
                )
            }
            content()
        }
    }
}

/** A small "dot + text" state marker. */
@Composable
fun Chip(text: String, color: Color) {
    Row(
        Modifier
            .clip(RoundedCornerShape(50))
            .background(color.copy(alpha = 0.14f))
            .padding(horizontal = 10.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Box(Modifier.size(7.dp).clip(CircleShape).background(color))
        Text(text, style = MaterialTheme.typography.labelMedium, color = color)
    }
}

private fun DrawScope.gauge(radiusFraction: Float, widthFraction: Float, value: Float, color: Color) {
    val stroke = size.minDimension * widthFraction
    val radius = size.minDimension / 2 * radiusFraction - stroke / 2
    val topLeft = Offset(center.x - radius, center.y - radius)
    val box = Size(radius * 2, radius * 2)
    // 270 degrees, open at the bottom, like the device's rings.
    drawArc(Track, 135f, 270f, false, topLeft, box, style = Stroke(stroke, cap = StrokeCap.Round))
    drawArc(color, 135f, 270f * value, false, topLeft, box, style = Stroke(stroke, cap = StrokeCap.Round))
}

/**
 * A miniature of one of the device's screens (0 clock, 1 telemetry, 2 limits). It is a symbol of
 * the screen, not a mirror of its numbers. [brightness] dims it the way the device is dimmed.
 */
@Composable
fun ScreenPreview(screen: Int, diameter: Dp, brightness: Float = 1f, caption: String? = null) {
    Box(
        Modifier
            .size(diameter)
            .clip(CircleShape)
            .background(Color.Black)
            .border(diameter / 40, Color(0xFF2A333D), CircleShape),
        contentAlignment = Alignment.Center,
    ) {
        Canvas(Modifier.fillMaxSize().padding(diameter / 16).aspectRatio(1f).alpha(0.25f + 0.75f * brightness)) {
            when (screen) {
                0 -> {
                    val stroke = size.minDimension * 0.035f
                    val radius = size.minDimension / 2 - stroke / 2
                    val topLeft = Offset(center.x - radius, center.y - radius)
                    drawArc(Track, 0f, 360f, false, topLeft, Size(radius * 2, radius * 2), style = Stroke(stroke))
                    drawArc(Orange, -90f, 215f, false, topLeft, Size(radius * 2, radius * 2), style = Stroke(stroke))
                }
                1 -> {
                    gauge(1f, 0.055f, 0.42f, Cyan)
                    gauge(0.84f, 0.055f, 0.68f, Green)
                    gauge(0.68f, 0.055f, 0.55f, Violet)
                }
                else -> gauge(1f, 0.085f, 0.66f, Clay)
            }
        }
        if (caption != null) {
            Text(
                caption,
                modifier = Modifier.alpha(0.35f + 0.65f * brightness),
                color = Color.White,
                fontWeight = FontWeight.SemiBold,
                fontSize = (diameter.value / 7).sp,
            )
        }
    }
}

/** A field for a value the device never sends back: empty means "keep what is saved". */
@Composable
fun SecretField(value: String, onValueChange: (String) -> Unit, label: String, saved: Boolean, error: String?) {
    var visible by remember { mutableStateOf(false) }
    OutlinedTextField(
        value = value,
        onValueChange = onValueChange,
        label = { Text(label) },
        placeholder = { if (saved) Text("збережено") },
        singleLine = true,
        isError = error != null,
        supportingText = { Text(error ?: if (saved) "Залиште порожнім, щоб не змінювати" else "") },
        visualTransformation = if (visible) VisualTransformation.None else PasswordVisualTransformation(),
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password),
        trailingIcon = {
            TextButton(onClick = { visible = !visible }) { Text(if (visible) "Сховати" else "Показати") }
        },
        modifier = Modifier.fillMaxWidth(),
    )
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun Dropdown(
    label: String,
    options: List<Pair<String, String>>,
    selected: String,
    fallback: String,
    onSelect: (String) -> Unit,
) {
    var expanded by remember { mutableStateOf(false) }
    ExposedDropdownMenuBox(expanded = expanded, onExpandedChange = { expanded = it }) {
        OutlinedTextField(
            value = options.firstOrNull { it.first == selected }?.second ?: fallback,
            onValueChange = {},
            readOnly = true,
            singleLine = true,
            label = { Text(label) },
            trailingIcon = { ExposedDropdownMenuDefaults.TrailingIcon(expanded = expanded) },
            modifier = Modifier.menuAnchor(MenuAnchorType.PrimaryNotEditable).fillMaxWidth(),
        )
        ExposedDropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
            options.forEach { (value, text) ->
                DropdownMenuItem(
                    text = { Text(text) },
                    onClick = {
                        onSelect(value)
                        expanded = false
                    },
                )
            }
        }
    }
}
