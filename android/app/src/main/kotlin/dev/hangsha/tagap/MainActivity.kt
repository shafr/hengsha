package dev.hangsha.tagap

import android.Manifest
import android.nfc.NfcAdapter
import android.nfc.Tag
import android.nfc.tech.Ndef
import android.os.Build
import android.os.Bundle
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import dev.hangsha.tagap.ui.*
import java.nio.charset.StandardCharsets

class MainActivity : ComponentActivity(), NfcAdapter.ReaderCallback {
    private val vm: TagApViewModel by viewModels()
    private var nfcAdapter: NfcAdapter? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        nfcAdapter = NfcAdapter.getDefaultAdapter(this)
        setContent {
            MaterialTheme {
                TagApRoot(vm)
            }
        }
    }

    override fun onResume() {
        super.onResume()
        val flags = NfcAdapter.FLAG_READER_NFC_A or
            NfcAdapter.FLAG_READER_NFC_B or
            NfcAdapter.FLAG_READER_NFC_V
        runCatching { nfcAdapter?.enableReaderMode(this, this, flags, null) }
    }

    override fun onPause() {
        super.onPause()
        runCatching { nfcAdapter?.disableReaderMode(this) }
    }

    override fun onTagDiscovered(tag: Tag) {
        val uidHex = tag.id?.joinToString(":") { "%02X".format(it.toInt() and 0xFF) } ?: "unknown"
        // Vibrate immediately on NFC detection before slow NDEF read!
        runOnUiThread { vibrateShort() }
        val eslId = extractHanshowEslId(tag)
        runOnUiThread {
            vm.onNfcTagTapped(eslId, uidHex)
        }
    }

    private fun extractHanshowEslId(tag: Tag): String? {
        val eslRegex = Regex("""([0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2})""")
        return runCatching {
            val ndef = Ndef.get(tag) ?: return null
            ndef.connect()
            try {
                val msg = ndef.ndefMessage ?: ndef.cachedNdefMessage ?: return null
                for (rec in msg.records) {
                    val text = String(rec.payload, StandardCharsets.UTF_8)
                    val m = eslRegex.find(text)
                    if (m != null) return m.groupValues[1].uppercase()
                }
                null
            } finally {
                runCatching { ndef.close() }
            }
        }.getOrNull()
    }

    private fun vibrateShort() {
        runCatching {
            val vib = if (Build.VERSION.SDK_INT >= 31) {
                (getSystemService(VIBRATOR_MANAGER_SERVICE) as VibratorManager).defaultVibrator
            } else {
                @Suppress("DEPRECATION")
                getSystemService(VIBRATOR_SERVICE) as Vibrator
            }
            vib.vibrate(VibrationEffect.createOneShot(90, VibrationEffect.DEFAULT_AMPLITUDE))
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun TagApRoot(vm: TagApViewModel) {
    val tab by vm.tab.collectAsState()
    val busy by vm.busy.collectAsState()
    val toast by vm.toast.collectAsState()
    val info by vm.info.collectAsState()
    val showPinPrompt by vm.showPinPrompt.collectAsState()
    val pinError by vm.pinError.collectAsState()
    val showRfOtaPage by vm.showRfOtaPage.collectAsState()
    val snackbarHostState = remember { SnackbarHostState() }

    val permLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { }

    LaunchedEffect(Unit) {
        val perms = if (Build.VERSION.SDK_INT >= 31) {
            arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
        }
        permLauncher.launch(perms)
    }

    LaunchedEffect(toast) {
        toast?.let {
            snackbarHostState.showSnackbar(it)
            vm.clearToast()
        }
    }

    val imagePicker = rememberLauncherForActivityResult(ActivityResultContracts.GetContent()) { uri ->
        uri?.let { vm.loadImageFromUri(it) }
    }
    val importJsonPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let { vm.importTagsFromUri(it) }
    }
    val exportJsonPicker = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        uri?.let { vm.exportTagsToUri(it) }
    }
    val otaBinPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let { vm.loadOtaBinaryFromUri(it) }
    }
    val rfOtaBinPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let { vm.loadRfOtaBinaryFromUri(it) }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(if (showRfOtaPage) "Experimental RF-OTA" else "TagAP Orchestrator") },
                navigationIcon = {
                    if (showRfOtaPage) {
                        IconButton(onClick = { vm.closeRfOtaPage() }) {
                            Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back")
                        }
                    }
                },
                actions = {
                    Text(
                        text = "v${BuildConfig.VERSION_NAME}",
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(end = 16.dp),
                    )
                },
            )
        },
        snackbarHost = { SnackbarHost(snackbarHostState) },
        bottomBar = {
            NavigationBar {
                NavigationBarItem(
                    selected = tab == AppTab.DASHBOARD,
                    onClick = { vm.selectTab(AppTab.DASHBOARD) },
                    icon = { Icon(Icons.Default.Bluetooth, contentDescription = null) },
                    label = { Text("Home") },
                )
                NavigationBarItem(
                    selected = tab == AppTab.TAGS,
                    onClick = { vm.selectTab(AppTab.TAGS) },
                    icon = { Icon(Icons.Default.Label, contentDescription = null) },
                    label = { Text("Tags") },
                )
                NavigationBarItem(
                    selected = tab == AppTab.COMPOSER,
                    onClick = { vm.selectTab(AppTab.COMPOSER) },
                    icon = { Icon(Icons.Default.Image, contentDescription = null) },
                    label = { Text("Compose") },
                )
                NavigationBarItem(
                    selected = tab == AppTab.MAINTENANCE,
                    onClick = { vm.selectTab(AppTab.MAINTENANCE) },
                    icon = { Icon(Icons.Default.SystemUpdate, contentDescription = null) },
                    label = { Text("OTA") },
                )
            }
        },
    ) { padding ->
        Box(Modifier.padding(padding)) {
            if (showRfOtaPage) {
                RfOtaLabScreen(
                    vm = vm,
                    onPickRfOtaBin = { rfOtaBinPicker.launch(arrayOf("*/*")) },
                )
            } else when (tab) {
                AppTab.DASHBOARD -> DashboardScreen(vm)
                AppTab.TAGS -> TagsScreen(
                    vm = vm,
                    onImportJson = { importJsonPicker.launch(arrayOf("application/json", "*/*")) },
                    onExportJson = { exportJsonPicker.launch("rf_tags.json") },
                )
                AppTab.COMPOSER -> ComposerScreen(
                    vm = vm,
                    onPickImage = { imagePicker.launch("image/*") },
                )
                AppTab.MAINTENANCE -> MaintenanceScreen(
                    vm = vm,
                    onPickOtaBin = { otaBinPicker.launch(arrayOf("*/*")) },
                )
            }
        }
    }

    if (showPinPrompt) {
        PinUnlockDialog(
            info = info,
            error = pinError,
            onUnlock = { vm.submitUnlockPin(it) },
            onResetWithNfc = { en, p -> vm.setOrDisablePin(en, p) },
            onRefreshInfo = { vm.refreshOrchestratorInfo() },
            onDismiss = { vm.dismissPinPrompt() },
        )
    }

    busy?.let { b ->
        AlertDialog(
            onDismissRequest = {},
            confirmButton = {},
            title = { Text(b.title) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    Text(b.message)
                    if (b.progress != null) {
                        LinearProgressIndicator(progress = { b.progress }, modifier = Modifier.fillMaxWidth())
                    } else {
                        LinearProgressIndicator(modifier = Modifier.fillMaxWidth())
                    }
                }
            },
        )
    }
}
