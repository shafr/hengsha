package dev.hangsha.protocol

/**
 * Dependency-free JSON serializer/parser compatible with tools/rf_tags.json.
 * Example format:
 * {
 *   "45-5E-92-2D": {
 *     "wkup": "50450466",
 *     "set_ch": 158,
 *     "grp_ch": 158,
 *     "data_ch": 158,
 *     "netmask": 28,
 *     "rssi": -37,
 *     "nickname": "Desk"
 *   }
 * }
 */
object TagRegistryJson {
    private val entryRegex = Regex(
        """"([0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2})"\s*:\s*\{([^}]*)\}"""
    )

    private fun extractString(body: String, key: String, default: String = ""): String {
        val m = Regex(""""$key"\s*:\s*"([^"]*)"""").find(body)
        return m?.groupValues?.get(1) ?: default
    }

    private fun extractInt(body: String, key: String, default: Int): Int {
        val m = Regex(""""$key"\s*:\s*(-?\d+)""").find(body)
        return m?.groupValues?.get(1)?.toIntOrNull() ?: default
    }

    fun parse(json: String): List<DiscoveredTag> {
        return entryRegex.findAll(json).map { m ->
            val id = m.groupValues[1].uppercase()
            val body = m.groupValues[2]
            DiscoveredTag(
                eslId = id,
                wkupHex = extractString(body, "wkup", "50450466"),
                setCh = extractInt(body, "set_ch", 158),
                grpCh = extractInt(body, "grp_ch", 158),
                dataCh = extractInt(body, "data_ch", 158),
                netmask = extractInt(body, "netmask", 0),
                rssi = extractInt(body, "rssi", -90),
                nickname = extractString(body, "nickname", ""),
            )
        }.toList()
    }

    fun format(tags: List<DiscoveredTag>): String {
        val sb = StringBuilder("{\n")
        tags.sortedBy { it.eslId }.forEachIndexed { idx, t ->
            sb.append("  \"${t.eslId}\": {\n")
            sb.append("    \"wkup\": \"${t.wkupHex}\",\n")
            sb.append("    \"set_ch\": ${t.setCh},\n")
            sb.append("    \"grp_ch\": ${t.grpCh},\n")
            sb.append("    \"data_ch\": ${t.dataCh},\n")
            sb.append("    \"netmask\": ${t.netmask},\n")
            sb.append("    \"rssi\": ${t.rssi}")
            if (t.nickname.isNotBlank()) {
                val safe = t.nickname.replace("\"", "")
                sb.append(",\n    \"nickname\": \"$safe\"")
            }
            sb.append("\n  }")
            if (idx + 1 < tags.size) sb.append(",")
            sb.append("\n")
        }
        sb.append("}\n")
        return sb.toString()
    }
}
