package dev.hangsha.tagap.data

import android.content.Context
import dev.hangsha.protocol.DiscoveredTag
import dev.hangsha.protocol.TagRegistryJson
import java.io.File

/**
 * Local JSON tag registry compatible with tools/rf_tags.json.
 */
class TagStore(context: Context) {
    private val file = File(context.filesDir, "rf_tags.json")

    fun load(): List<DiscoveredTag> {
        if (!file.exists()) return emptyList()
        return runCatching { TagRegistryJson.parse(file.readText()) }.getOrDefault(emptyList())
    }

    fun save(tags: List<DiscoveredTag>) {
        file.writeText(TagRegistryJson.format(tags))
    }

    fun merge(existing: List<DiscoveredTag>, incoming: List<DiscoveredTag>): List<DiscoveredTag> {
        val map = LinkedHashMap<String, DiscoveredTag>()
        existing.forEach { map[it.eslId] = it }
        incoming.forEach { t ->
            val prev = map[t.eslId]
            map[t.eslId] = if (prev != null && t.nickname.isBlank()) t.copy(nickname = prev.nickname) else t
        }
        val merged = map.values.sortedByDescending { it.rssi }
        save(merged)
        return merged
    }

    fun exportJson(tags: List<DiscoveredTag>): String = TagRegistryJson.format(tags)

    fun importJson(existing: List<DiscoveredTag>, json: String): List<DiscoveredTag> {
        val parsed = TagRegistryJson.parse(json)
        return merge(existing, parsed)
    }
}

/**
 * Remembers the 6-digit connection PIN per orchestrator ESL-ID so reconnects
 * unlock seamlessly after the user enters it once.
 */
class PinStore(context: Context) {
    private val prefs = context.getSharedPreferences("tagap_pins", Context.MODE_PRIVATE)

    fun get(eslId: String): String? = prefs.getString(eslId.uppercase(), null)

    fun save(eslId: String, pin: String) {
        prefs.edit().putString(eslId.uppercase(), pin.trim()).apply()
    }

    fun clear(eslId: String) {
        prefs.edit().remove(eslId.uppercase()).apply()
    }
}
