package dev.hangsha.tagap.ui

import androidx.compose.foundation.Image
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import dev.hangsha.protocol.*
import dev.hangsha.tagap.ble.BleLinkState
import dev.hangsha.tagap.imaging.DitherMode

@Composable
fun DashboardScreen(vm: TagApViewModel) {
    val link by vm.linkState.collectAsState()
    val scanned by vm.scanned.collectAsState()
    val info by vm.info.collectAsState()
    val lastAdv by vm.lastAdv.collectAsState()
    val lastJob by vm.lastJob.collectAsState()
    val tags by vm.tags.collectAsState()

    LazyColumn(
        modifier = Modifier.fillMaxSize().padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        item {
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text("Orchestrator Tag", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                        Spacer(Modifier.weight(1f))
                        AssistChip(onClick = {}, label = { Text(link.name) })
                    }
                    if (info != null) {
                        val inf = info!!
                        val lockLabel = when {
                            !inf.pinEnabled -> "Open (No PIN)"
                            inf.sessionUnlocked -> "PIN Unlocked"
                            inf.nfcPresent -> "Locked (NFC ${inf.nfcWindowRemS}s)"
                            else -> "PIN Locked"
                        }
                        Text("ID: ${inf.ownEslIdFormatted}   FW: ${inf.fwVersion}", fontFamily = FontFamily.Monospace)
                        Text("Battery: ${"%.2f".format(inf.battMv / 1000f)} V   Temp: ${inf.epdTempC}°C   Tags: ${inf.tagCount}")
                        Text("Security: $lockLabel", style = MaterialTheme.typography.bodySmall)
                    } else if (lastAdv != null) {
                        val a = lastAdv!!
                        Text("Adv ID: ${a.ownEslIdFormatted}   State: ${a.state.label}", fontFamily = FontFamily.Monospace)
                        Text("Battery: ${"%.2f".format(a.battMv / 1000f)} V   Last ACK: ${a.ackHex} (${a.lastRssi} dBm)")
                    } else {
                        Text("No orchestrator connected. Scan for TagAP-* over BLE.")
                    }

                    if (link == BleLinkState.CONNECTED) {
                        val isLocked = info?.let { it.pinEnabled && !it.sessionUnlocked } == true
                        if (isLocked) {
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                Button(onClick = { vm.openPinPrompt() }) { Text("Unlock with PIN / NFC") }
                                OutlinedButton(onClick = { vm.disconnect() }) { Text("Disconnect") }
                            }
                        } else {
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                Button(onClick = { vm.startSniff(30) }) { Text("Sniff 30s") }
                                OutlinedButton(onClick = { vm.forceEpdRefresh(true) }) { Text("Refresh EPD") }
                            }
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                OutlinedButton(onClick = { vm.enterDeepSleep() }) { Text("Sleep (NFC Wake)") }
                                OutlinedButton(onClick = { vm.disconnect() }) { Text("Disconnect") }
                            }
                        }
                    } else {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            Button(onClick = { vm.startScan() }) { Text("Scan BLE") }
                            if (link == BleLinkState.SCANNING) {
                                OutlinedButton(onClick = { vm.stopScan() }) { Text("Stop") }
                            }
                        }
                    }
                }
            }
        }

        if (lastJob != null) {
            item {
                val j = lastJob!!
                Card(modifier = Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        Text("Last RF Job (#${j.jobSeq})", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
                        Text("Result: ${j.err.label}   ACK: ${j.ackHex}   RSSI: ${j.rssi} dBm", fontFamily = FontFamily.Monospace)
                        Text("Chunks: ${j.chunksTotal} (retried: ${j.chunksRetried})   Time: ${"%.1f".format(j.elapsedMs / 1000f)}s")
                    }
                }
            }
        }

        if (scanned.isNotEmpty() && link != BleLinkState.CONNECTED) {
            item {
                Text("Discovered Orchestrators", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
            }
            items(scanned, key = { it.address }) { dev ->
                Card(modifier = Modifier.fillMaxWidth()) {
                    Row(
                        modifier = Modifier.padding(12.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(Modifier.weight(1f)) {
                            Text(dev.name, fontWeight = FontWeight.Bold)
                            Text("${dev.address}  (${dev.rssi} dBm)", style = MaterialTheme.typography.bodySmall, fontFamily = FontFamily.Monospace)
                            dev.mfg?.let { m ->
                                Text("${m.state.label} • ${"%.2f".format(m.battMv / 1000f)}V • ${m.tagCount} tags", style = MaterialTheme.typography.bodySmall)
                            }
                        }
                        Button(onClick = { vm.connect(dev.address) }) { Text("Connect") }
                    }
                }
            }
        }

        item {
            Text("Local Tag Registry: ${tags.size} tags saved", style = MaterialTheme.typography.bodySmall)
        }
    }
}

@Composable
fun TagsScreen(
    vm: TagApViewModel,
    onImportJson: () -> Unit,
    onExportJson: () -> Unit,
) {
    val tags by vm.tags.collectAsState()
    val link by vm.linkState.collectAsState()
    var query by remember { mutableStateOf("") }
    var showAddDialog by remember { mutableStateOf(false) }

    if (showAddDialog) {
        AddTagDialog(
            onDismiss = { showAddDialog = false },
            onAdd = { id, nick, nm, wkup, ch ->
                val err = vm.addManualTag(id, nick, nm, wkup, ch)
                if (err == null) showAddDialog = false
                err
            },
        )
    }

    val filtered = remember(tags, query) {
        if (query.isBlank()) tags else tags.filter {
            it.eslId.contains(query, ignoreCase = true) || it.nickname.contains(query, ignoreCase = true)
        }
    }

    Column(Modifier.fillMaxSize().padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
            Button(
                onClick = { vm.startSniff(30) },
                enabled = link == BleLinkState.CONNECTED,
            ) { Text("Sniff 30s") }
            OutlinedButton(
                onClick = { vm.startSniff(180) },
                enabled = link == BleLinkState.CONNECTED,
            ) { Text("180s") }
            OutlinedButton(onClick = { showAddDialog = true }) { Text("+ ID") }
            Spacer(Modifier.weight(1f))
            IconButton(
                onClick = { vm.syncTagsFromOrchestrator() },
                enabled = link == BleLinkState.CONNECTED,
            ) { Icon(Icons.Default.Sync, contentDescription = "Sync cached tags from TagAP") }
            IconButton(onClick = onImportJson) { Icon(Icons.Default.FileOpen, contentDescription = "Import rf_tags.json") }
            IconButton(onClick = onExportJson) { Icon(Icons.Default.Save, contentDescription = "Export rf_tags.json") }
        }

        OutlinedTextField(
            value = query,
            onValueChange = { query = it },
            label = { Text("Filter ESL-ID or nickname") },
            singleLine = true,
            modifier = Modifier.fillMaxWidth(),
        )

        if (filtered.isEmpty()) {
            Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Text("No tags yet. Sniff ch 2 or import tools/rf_tags.json.")
            }
        } else {
            LazyColumn(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                items(filtered, key = { it.eslId }) { tag ->
                    Card(modifier = Modifier.fillMaxWidth()) {
                        Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                Column(Modifier.weight(1f)) {
                                    Text(
                                        if (tag.nickname.isNotBlank()) "${tag.nickname} (${tag.eslId})" else tag.eslId,
                                        fontWeight = FontWeight.Bold,
                                        fontFamily = FontFamily.Monospace,
                                    )
                                    val nmLabel = if (tag.netmask >= 160) "Auto" else tag.netmask.toString()
                                    val rssiLabel = if (tag.rssi == 0) "manual" else "${tag.rssi} dBm"
                                    Text(
                                        "wkup=${tag.wkupHex}  ch=${tag.setCh}/${tag.grpCh}/${tag.dataCh}  nm=$nmLabel  $rssiLabel",
                                        style = MaterialTheme.typography.bodySmall,
                                        fontFamily = FontFamily.Monospace,
                                    )
                                }
                            }
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                Button(onClick = { vm.selectTagForCompose(tag) }) { Text("Compose") }
                                OutlinedButton(
                                    onClick = { vm.blinkTagLed(tag) },
                                    enabled = link == BleLinkState.CONNECTED,
                                ) { Text("Blink LED") }
                                OutlinedButton(
                                    onClick = { vm.switchTagPage(tag, 0) },
                                    enabled = link == BleLinkState.CONNECTED,
                                ) { Text("Pg 0") }
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
fun ComposerScreen(
    vm: TagApViewModel,
    onPickImage: () -> Unit,
) {
    val selectedTag by vm.selectedTag.collectAsState()
    val tags by vm.tags.collectAsState()
    val link by vm.linkState.collectAsState()
    val mode by vm.composeMode.collectAsState()
    val page by vm.targetPage.collectAsState()
    val preview by vm.preview.collectAsState()
    val title by vm.labelTitle.collectAsState()
    val sub by vm.labelSubtitle.collectAsState()
    val qrTitle by vm.qrTitle.collectAsState()
    val qrContent by vm.qrContent.collectAsState()
    val dither by vm.ditherMode.collectAsState()
    val redBias by vm.redBias.collectAsState()

    var showAddDialog by remember { mutableStateOf(false) }
    var tagMenuExpanded by remember { mutableStateOf(false) }

    if (showAddDialog) {
        AddTagDialog(
            onDismiss = { showAddDialog = false },
            onAdd = { id, nick, nm, wkup, ch ->
                val err = vm.addManualTag(id, nick, nm, wkup, ch)
                if (err == null) showAddDialog = false
                err
            },
        )
    }

    Column(
        modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Text(
                    text = "Target: ${selectedTag?.let { if (it.nickname.isNotBlank()) "${it.nickname} (${it.eslId})" else it.eslId } ?: "None selected"}",
                    style = MaterialTheme.typography.titleSmall,
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                )
                selectedTag?.let { t ->
                    val nmTxt = if (t.netmask >= 160) "Auto (no sniff needed)" else "${t.netmask}"
                    Text(
                        "ch=${t.dataCh}  wkup=${t.wkupHex}  netmask=$nmTxt",
                        style = MaterialTheme.typography.bodySmall,
                        fontFamily = FontFamily.Monospace,
                    )
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Box {
                        OutlinedButton(
                            onClick = { tagMenuExpanded = true },
                            enabled = tags.isNotEmpty(),
                        ) {
                            Text(if (tags.isEmpty()) "No Saved Tags" else "Select Tag (${tags.size})")
                        }
                        DropdownMenu(
                            expanded = tagMenuExpanded,
                            onDismissRequest = { tagMenuExpanded = false },
                        ) {
                            tags.forEach { t ->
                                DropdownMenuItem(
                                    text = {
                                        Text(
                                            if (t.nickname.isNotBlank()) "${t.nickname} (${t.eslId})" else t.eslId,
                                            fontFamily = FontFamily.Monospace,
                                        )
                                    },
                                    onClick = {
                                        vm.selectTag(t)
                                        tagMenuExpanded = false
                                    },
                                )
                            }
                        }
                    }
                    Button(onClick = { showAddDialog = true }) {
                        Text("+ Enter Tag ID")
                    }
                }
            }
        }

        SingleChoiceSegmentedButtonRow(modifier = Modifier.fillMaxWidth()) {
            ComposeMode.entries.forEachIndexed { idx, m ->
                SegmentedButton(
                    selected = mode == m,
                    onClick = { vm.setComposeMode(m) },
                    shape = SegmentedButtonDefaults.itemShape(idx, ComposeMode.entries.size),
                ) { Text(m.name) }
            }
        }

        // Live 200x200 BWR Preview
        preview?.let { p ->
            Column(horizontalAlignment = Alignment.CenterHorizontally, modifier = Modifier.fillMaxWidth()) {
                Image(
                    bitmap = p.previewBitmap.asImageBitmap(),
                    contentDescription = "200x200 BWR Preview",
                    modifier = Modifier.size(200.dp).border(2.dp, Color.DarkGray),
                )
                Spacer(Modifier.height(4.dp))
                Text(
                    "GZIP OSD: ${p.osdStream.size} B  •  ${p.rfChunks} RF chunks  •  Page $page",
                    style = MaterialTheme.typography.bodySmall,
                    fontFamily = FontFamily.Monospace,
                )
                p.warning?.let { w ->
                    Text(w, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                }
            }
        }

        when (mode) {
            ComposeMode.LABEL -> {
                OutlinedTextField(
                    value = title,
                    onValueChange = { vm.setLabelTitle(it) },
                    label = { Text("Red Header Title") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = sub,
                    onValueChange = { vm.setLabelSubtitle(it) },
                    label = { Text("Black Subtitle (up to 3 lines)") },
                    minLines = 2,
                    maxLines = 3,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            ComposeMode.QR -> {
                OutlinedTextField(
                    value = qrTitle,
                    onValueChange = { vm.setQrTitle(it) },
                    label = { Text("Optional Red Top Title") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = qrContent,
                    onValueChange = { vm.setQrContent(it) },
                    label = { Text("QR Text / URL") },
                    minLines = 2,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            ComposeMode.IMAGE -> {
                Button(onClick = onPickImage, modifier = Modifier.fillMaxWidth()) {
                    Text("Pick Photo from Gallery")
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    FilterChip(
                        selected = dither == DitherMode.FLOYD_STEINBERG,
                        onClick = { vm.setDitherMode(DitherMode.FLOYD_STEINBERG) },
                        label = { Text("Floyd-Steinberg Dither") },
                    )
                    FilterChip(
                        selected = dither == DitherMode.THRESHOLD,
                        onClick = { vm.setDitherMode(DitherMode.THRESHOLD) },
                        label = { Text("Crisp Threshold") },
                    )
                }
                Text("Red Sensitivity: ${"%.2f".format(redBias)}", style = MaterialTheme.typography.bodySmall)
                Slider(value = redBias, onValueChange = { vm.setRedBias(it) }, valueRange = -0.4f..0.4f)
            }
        }

        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Text("Flash Page:")
            (0..3).forEach { pg ->
                FilterChip(selected = page == pg, onClick = { vm.setTargetPage(pg) }, label = { Text("$pg") })
            }
        }

        Button(
            onClick = { vm.sendComposedToSelectedTag() },
            enabled = link == BleLinkState.CONNECTED && selectedTag != null && preview != null,
            modifier = Modifier.fillMaxWidth(),
        ) {
            Text("Send to Tag via Orchestrator")
        }
    }
}

@Composable
fun MaintenanceScreen(
    vm: TagApViewModel,
    onPickOtaBin: () -> Unit,
) {
    val link by vm.linkState.collectAsState()
    val info by vm.info.collectAsState()
    val fileName by vm.otaFileName.collectAsState()
    val otaImage by vm.otaImage.collectAsState()
    val otaErr by vm.otaError.collectAsState()
    var showChangePinDialog by remember { mutableStateOf(false) }

    if (showChangePinDialog) {
        ChangePinDialog(
            onDismiss = { showChangePinDialog = false },
            onSave = { newPin ->
                vm.setOrDisablePin(true, newPin)
                showChangePinDialog = false
            },
        )
    }

    Column(
        modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Text("Security & Connection PIN", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                val inf = info
                val statusText = when {
                    inf == null -> "Connect to TagAP to manage connection PIN."
                    !inf.pinEnabled -> "PIN Lock: Disabled (any nearby BLE device can connect)"
                    inf.sessionUnlocked -> "PIN Lock: Enabled & Unlocked (saved on this phone)"
                    inf.nfcPresent -> "PIN Lock: Locked — NFC Presence Active (${inf.nfcWindowRemS}s): reset allowed!"
                    else -> "PIN Lock: Locked — enter PIN or tap phone NFC to reveal/reset"
                }
                Text(statusText, style = MaterialTheme.typography.bodySmall)
                val canManage = link == BleLinkState.CONNECTED && (inf?.sessionUnlocked == true || inf?.nfcPresent == true)
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Button(
                        onClick = { showChangePinDialog = true },
                        enabled = canManage,
                    ) { Text(if (inf?.pinEnabled == true) "Change PIN" else "Enable PIN") }
                    if (inf?.pinEnabled == true) {
                        OutlinedButton(
                            onClick = { vm.revealPinOnTagScreen() },
                            enabled = canManage,
                        ) { Text("Show on EPD") }
                        OutlinedButton(
                            onClick = { vm.setOrDisablePin(false) },
                            enabled = canManage,
                        ) { Text("Disable") }
                    }
                }
            }
        }

        HorizontalDivider()

        Text("Power & Auto-Sleep", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                val curMin = info?.autoSleepMin ?: 0
                Text(
                    if (curMin == 0) "Auto-sleep after inactivity: Off (BLE stays on)"
                    else "Auto-sleep after inactivity: $curMin min (tap NFC to wake)",
                    style = MaterialTheme.typography.bodySmall,
                )
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf(0 to "Off", 5 to "5m", 15 to "15m", 30 to "30m", 60 to "60m").forEach { (mins, lbl) ->
                        FilterChip(
                            selected = curMin == mins,
                            onClick = { vm.setAutoSleepMinutes(mins) },
                            enabled = link == BleLinkState.CONNECTED,
                            label = { Text(lbl) },
                        )
                    }
                }
            }
        }

        HorizontalDivider()

        Text("Orchestrator Self-OTA & Maintenance", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
        Text(
            "Flash a validated app-region binary (tag_ap_app.bin or stock imgB.bin) to dst=0xD000 over BLE. " +
                "The stock bootloader verifies CRC-16/XMODEM before replacing the app.",
            style = MaterialTheme.typography.bodySmall,
        )

        info?.let {
            Text("Current FW: ${it.fwVersion}  •  ID: ${it.ownEslIdFormatted}  •  Battery: ${"%.2f".format(it.battMv / 1000f)}V",
                fontFamily = FontFamily.Monospace)
        }

        OutlinedButton(onClick = onPickOtaBin, modifier = Modifier.fillMaxWidth()) {
            Text("Select Firmware .bin File")
        }

        otaErr?.let { err ->
            Text("Validation error: $err", color = MaterialTheme.colorScheme.error)
        }

        otaImage?.let { img ->
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(fileName ?: "firmware.bin", fontWeight = FontWeight.Bold)
                    Text("Header: KNLT OK   dst: 0x0000D000", fontFamily = FontFamily.Monospace)
                    Text("Total size: ${img.bytes.size} B   Ramcode (+0x1A): 0x${img.ramcodeCopySize.toString(16)}", fontFamily = FontFamily.Monospace)
                    Text("CRC-16/XMODEM: 0x${"%04X".format(img.crc16Xmodem)}", fontFamily = FontFamily.Monospace)
                }
            }
            Button(
                onClick = { vm.startSelfOta() },
                enabled = link == BleLinkState.CONNECTED,
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text("Flash Orchestrator over BLE")
            }
        }

        HorizontalDivider()

        Text("Experimental Tools", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("Flash Stock Tag via 2.4 GHz RF-OTA", fontWeight = FontWeight.Bold)
                Text(
                    "Experimental Phase 3 feature: streams class 0x20 OTA firmware from this Orchestrator " +
                        "to another unmodified 350R-N tag without wires.",
                    style = MaterialTheme.typography.bodySmall,
                )
                OutlinedButton(
                    onClick = { vm.openRfOtaPage() },
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Text("Open Experimental RF-OTA Page")
                }
            }
        }
    }
}

@Composable
fun RfOtaLabScreen(
    vm: TagApViewModel,
    onPickRfOtaBin: () -> Unit,
) {
    val link by vm.linkState.collectAsState()
    val tags by vm.tags.collectAsState()
    val selectedTag by vm.selectedTag.collectAsState()
    val fileName by vm.rfOtaFileName.collectAsState()
    val manifest by vm.rfOtaManifest.collectAsState()
    val rfOtaErr by vm.rfOtaError.collectAsState()

    var riskAccepted by remember { mutableStateOf(false) }
    var showConfirm by remember { mutableStateOf(false) }
    var showAddDialog by remember { mutableStateOf(false) }
    var tagMenuExpanded by remember { mutableStateOf(false) }

    if (showAddDialog) {
        AddTagDialog(
            onDismiss = { showAddDialog = false },
            onAdd = { id, nick, nm, wkup, ch ->
                val err = vm.addManualTag(id, nick, nm, wkup, ch)
                if (err == null) showAddDialog = false
                err
            },
        )
    }

    if (showConfirm && selectedTag != null && manifest != null) {
        AlertDialog(
            onDismissRequest = { showConfirm = false },
            title = { Text("Start Experimental RF-OTA?") },
            text = {
                Text(
                    "Target: ${selectedTag!!.eslId}\n" +
                        "Manifest: ${manifest!!.size} B (${(manifest!!.size + 19) / 20} RF chunks)\n\n" +
                        "Keep the Orchestrator powered and near the target tag for ~2–3 minutes. " +
                        "Do not close the app or tap NFC during transfer."
                )
            },
            confirmButton = {
                Button(
                    colors = ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.error),
                    onClick = {
                        showConfirm = false
                        vm.startRfOtaToTargetTag()
                    },
                ) { Text("Flash Stock Tag") }
            },
            dismissButton = {
                TextButton(onClick = { showConfirm = false }) { Text("Cancel") }
            },
        )
    }

    Column(
        modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Card(
            colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.errorContainer),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Icon(Icons.Default.Warning, contentDescription = null, tint = MaterialTheme.colorScheme.onErrorContainer)
                    Text(
                        "EXPERIMENTAL — USE WITH CAUTION",
                        style = MaterialTheme.typography.titleSmall,
                        fontWeight = FontWeight.Bold,
                        color = MaterialTheme.colorScheme.onErrorContainer,
                    )
                }
                Text(
                    "This Phase 3 feature streams class 0x20 OTA chunks over 2.4 GHz RF directly into " +
                        "a stock Hanshow 350R-N tag's 0x40000 OTA slot (~7 batches, ~2–3 min).\n" +
                        "• First test on a wired tag with SWS backup whenever possible.\n" +
                        "• A weak battery, wrong firmware variant, or interrupted transfer may require SWS recovery.",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onErrorContainer,
                )
            }
        }

        Card(modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Text(
                    "Target Stock Tag: ${selectedTag?.let { if (it.nickname.isNotBlank()) "${it.nickname} (${it.eslId})" else it.eslId } ?: "None"}",
                    style = MaterialTheme.typography.titleSmall,
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                )
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Box {
                        OutlinedButton(onClick = { tagMenuExpanded = true }, enabled = tags.isNotEmpty()) {
                            Text(if (tags.isEmpty()) "No Saved Tags" else "Select Tag (${tags.size})")
                        }
                        DropdownMenu(expanded = tagMenuExpanded, onDismissRequest = { tagMenuExpanded = false }) {
                            tags.forEach { t ->
                                DropdownMenuItem(
                                    text = { Text(if (t.nickname.isNotBlank()) "${t.nickname} (${t.eslId})" else t.eslId, fontFamily = FontFamily.Monospace) },
                                    onClick = { vm.selectTag(t); tagMenuExpanded = false },
                                )
                            }
                        }
                    }
                    OutlinedButton(onClick = { showAddDialog = true }) { Text("+ Enter ID") }
                }
            }
        }

        OutlinedButton(onClick = onPickRfOtaBin, modifier = Modifier.fillMaxWidth()) {
            Text("Select Firmware .bin (auto-wrapped for RF-OTA)")
        }

        rfOtaErr?.let { Text("Error: $it", color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall) }

        manifest?.let { m ->
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(fileName ?: "tag_ap_app.bin", fontWeight = FontWeight.Bold)
                    Text("Manifest: ${m.size} B  •  ${(m.size + 19) / 20} RF chunks", fontFamily = FontFamily.Monospace)
                    Text("Compat: 0x56A24000  •  dst: 0x0000D000  •  MD5 OK", fontFamily = FontFamily.Monospace)
                }
            }
        }

        Row(verticalAlignment = Alignment.CenterVertically) {
            Checkbox(checked = riskAccepted, onCheckedChange = { riskAccepted = it })
            Text(
                "I understand this is experimental and accept the risk of flashing the target tag over RF.",
                style = MaterialTheme.typography.bodySmall,
            )
        }

        Button(
            onClick = { showConfirm = true },
            enabled = link == BleLinkState.CONNECTED && selectedTag != null && manifest != null && riskAccepted,
            colors = ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.error),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Text("Send Experimental RF-OTA to Target Tag")
        }
    }
}

@Composable
fun AddTagDialog(
    onDismiss: () -> Unit,
    onAdd: (eslId: String, nickname: String, netmaskText: String, wkupHex: String, channel: Int) -> String?,
) {
    var eslId by remember { mutableStateOf("") }
    var nickname by remember { mutableStateOf("") }
    var netmask by remember { mutableStateOf("") }
    var wkup by remember { mutableStateOf("50450466") }
    var channel by remember { mutableStateOf("158") }
    var showAdvanced by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf<String?>(null) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Enter Target Tag ID") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    "Type the 8-hex ESL-ID (e.g. 45-5E-92-2D). Leave Netmask blank to target without sniffing.",
                    style = MaterialTheme.typography.bodySmall,
                )
                OutlinedTextField(
                    value = eslId,
                    onValueChange = { eslId = it; error = null },
                    label = { Text("ESL-ID (e.g. 45-5E-92-2D)") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = nickname,
                    onValueChange = { nickname = it },
                    label = { Text("Nickname (optional)") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                TextButton(onClick = { showAdvanced = !showAdvanced }) {
                    Text(if (showAdvanced) "Hide RF Advanced" else "RF Advanced (optional)")
                }
                if (showAdvanced) {
                    OutlinedTextField(
                        value = netmask,
                        onValueChange = { netmask = it; error = null },
                        label = { Text("Netmask 0..159 (blank = Auto)") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    OutlinedTextField(
                        value = wkup,
                        onValueChange = { wkup = it; error = null },
                        label = { Text("WakeUp ID (default 50450466)") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    OutlinedTextField(
                        value = channel,
                        onValueChange = { channel = it; error = null },
                        label = { Text("RF Channel (default 158)") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
                error?.let { Text(it, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall) }
            }
        },
        confirmButton = {
            Button(onClick = {
                val ch = channel.trim().toIntOrNull() ?: 158
                error = onAdd(eslId, nickname, netmask, wkup, ch)
            }) { Text("Save & Select") }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text("Cancel") }
        },
    )
}

@Composable
fun PinUnlockDialog(
    info: TagApInfo?,
    error: String?,
    onUnlock: (String) -> Unit,
    onResetWithNfc: (enable: Boolean, newPin: String) -> Unit,
    onRefreshInfo: () -> Unit,
    onDismiss: () -> Unit,
) {
    var pin by remember { mutableStateOf("") }
    var resetMode by remember { mutableStateOf(false) }
    val nfcActive = info?.nfcPresent == true

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(if (resetMode) "Reset TagAP PIN (NFC)" else "Unlock TagAP") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                if (nfcActive) {
                    Text(
                        "NFC Presence Active (${info?.nfcWindowRemS ?: 0}s)! Current PIN is shown on the tag's screen, or you can set/disable the PIN directly below.",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.primary,
                    )
                } else {
                    Text(
                        "Enter the 6-digit PIN shown on the orchestrator's screen. Forgot it? Tap your phone to the tag's NFC to show the PIN on its screen and unlock PIN reset.",
                        style = MaterialTheme.typography.bodySmall,
                    )
                }

                OutlinedTextField(
                    value = pin,
                    onValueChange = { if (it.length <= 6 && it.all { c -> c in '0'..'9' }) pin = it },
                    label = { Text(if (resetMode) "New 6-digit PIN" else "6-digit PIN") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )

                error?.let {
                    Text(it, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                }

                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (nfcActive) {
                        TextButton(onClick = { resetMode = !resetMode }) {
                            Text(if (resetMode) "Back to Unlock" else "Reset / Change PIN")
                        }
                        TextButton(onClick = { onResetWithNfc(false, "000000") }) {
                            Text("Disable PIN")
                        }
                    } else {
                        TextButton(onClick = onRefreshInfo) {
                            Text("Check NFC Tap")
                        }
                    }
                }
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    if (resetMode && nfcActive) onResetWithNfc(true, pin) else onUnlock(pin)
                },
                enabled = pin.length == 6,
            ) {
                Text(if (resetMode && nfcActive) "Save New PIN" else "Unlock")
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text("Cancel") }
        },
    )
}

@Composable
fun ChangePinDialog(
    onDismiss: () -> Unit,
    onSave: (String) -> Unit,
) {
    var pin by remember { mutableStateOf("") }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Set 6-Digit Connection PIN") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    "Other phones will need this PIN to control or flash your TagAP orchestrator. Saved automatically on this phone.",
                    style = MaterialTheme.typography.bodySmall,
                )
                OutlinedTextField(
                    value = pin,
                    onValueChange = { if (it.length <= 6 && it.all { c -> c in '0'..'9' }) pin = it },
                    label = { Text("New 6-digit PIN") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        },
        confirmButton = {
            Button(onClick = { onSave(pin) }, enabled = pin.length == 6) { Text("Save PIN") }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text("Cancel") }
        },
    )
}
