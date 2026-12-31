package io.umeshu.mobile.automation

import kotlin.math.floor

/**
 * Pure-Kotlin RFC 8259 JSON AST, parser, and serializer.
 * Kept free of Android framework stubs so automation modules can be unit-tested directly on the JVM.
 */
sealed class JsonValue {
    abstract fun toJsonString(): String
}

data object JsonNull : JsonValue() {
    override fun toJsonString(): String = "null"
}

data class JsonBool(val value: Boolean) : JsonValue() {
    override fun toJsonString(): String = if (value) "true" else "false"
}

data class JsonNumber(val raw: String, val doubleValue: Double, val longValue: Long?) : JsonValue() {
    init {
        require(doubleValue.isFinite()) { "Non-finite JSON number: $raw" }
    }

    fun asExactLong(): Long? {
        if (longValue != null) return longValue
        if (!doubleValue.isFinite() || floor(doubleValue) != doubleValue) return null
        if (doubleValue < Long.MIN_VALUE.toDouble() || doubleValue > Long.MAX_VALUE.toDouble()) return null
        return doubleValue.toLong()
    }

    fun asExactInt(): Int? {
        val v = asExactLong() ?: return null
        return if (v in Int.MIN_VALUE.toLong()..Int.MAX_VALUE.toLong()) v.toInt() else null
    }

    override fun toJsonString(): String = raw

    companion object {
        fun of(value: Int): JsonNumber = JsonNumber(value.toString(), value.toDouble(), value.toLong())
        fun of(value: Long): JsonNumber = JsonNumber(value.toString(), value.toDouble(), value)
        fun of(value: Double): JsonNumber {
            require(value.isFinite()) { "Non-finite JSON number" }
            val raw = if (floor(value) == value && value >= Long.MIN_VALUE.toDouble() && value <= Long.MAX_VALUE.toDouble()) {
                val lv = value.toLong()
                if (lv.toDouble() == value) "$lv.0" else value.toString()
            } else {
                value.toString()
            }
            return JsonNumber(raw, value, null)
        }
    }
}

data class JsonString(val value: String) : JsonValue() {
    override fun toJsonString(): String = encodeJsonString(value)
}

data class JsonArray(val elements: List<JsonValue> = emptyList()) : JsonValue() {
    val size: Int get() = elements.size
    operator fun get(index: Int): JsonValue = elements[index]

    override fun toJsonString(): String = buildString {
        append('[')
        elements.forEachIndexed { index, element ->
            if (index > 0) append(',')
            append(element.toJsonString())
        }
        append(']')
    }
}

data class JsonObject(val fields: Map<String, JsonValue> = emptyMap()) : JsonValue() {
    val size: Int get() = fields.size
    operator fun get(key: String): JsonValue? = fields[key]
    fun containsKey(key: String): Boolean = fields.containsKey(key)

    fun optString(key: String): String? = (fields[key] as? JsonString)?.value
    fun optBoolean(key: String): Boolean? = (fields[key] as? JsonBool)?.value
    fun optInt(key: String): Int? = (fields[key] as? JsonNumber)?.asExactInt()
    fun optLong(key: String): Long? = (fields[key] as? JsonNumber)?.asExactLong()
    fun optDouble(key: String): Double? = (fields[key] as? JsonNumber)?.doubleValue
    fun optObject(key: String): JsonObject? = fields[key] as? JsonObject
    fun optArray(key: String): JsonArray? = fields[key] as? JsonArray

    override fun toJsonString(): String = buildString {
        append('{')
        var first = true
        for ((k, v) in fields) {
            if (!first) append(',')
            first = false
            append(encodeJsonString(k))
            append(':')
            append(v.toJsonString())
        }
        append('}')
    }
}

class JsonObjectBuilder {
    private val map = LinkedHashMap<String, JsonValue>()

    fun put(key: String, value: JsonValue): JsonObjectBuilder {
        map[key] = value
        return this
    }

    fun put(key: String, value: String?): JsonObjectBuilder {
        map[key] = value?.let(::JsonString) ?: JsonNull
        return this
    }

    fun put(key: String, value: Boolean?): JsonObjectBuilder {
        map[key] = value?.let(::JsonBool) ?: JsonNull
        return this
    }

    fun put(key: String, value: Int?): JsonObjectBuilder {
        map[key] = value?.let(JsonNumber::of) ?: JsonNull
        return this
    }

    fun put(key: String, value: Long?): JsonObjectBuilder {
        map[key] = value?.let(JsonNumber::of) ?: JsonNull
        return this
    }

    fun put(key: String, value: Double?): JsonObjectBuilder {
        map[key] = value?.let(JsonNumber::of) ?: JsonNull
        return this
    }

    fun putIfNotNull(key: String, value: String?): JsonObjectBuilder {
        if (value != null) map[key] = JsonString(value)
        return this
    }

    fun putIfNotNull(key: String, value: JsonValue?): JsonObjectBuilder {
        if (value != null) map[key] = value
        return this
    }

    fun build(): JsonObject = JsonObject(LinkedHashMap(map))
}

fun jsonObject(block: JsonObjectBuilder.() -> Unit): JsonObject =
    JsonObjectBuilder().apply(block).build()

fun jsonArray(vararg values: JsonValue): JsonArray = JsonArray(values.toList())

fun jsonStringArray(values: Iterable<String>): JsonArray =
    JsonArray(values.map(::JsonString))

fun encodeJsonString(value: String): String = buildString(value.length + 2) {
    append('"')
    for (ch in value) {
        when (ch) {
            '"' -> append("\\\"")
            '\\' -> append("\\\\")
            '\b' -> append("\\b")
            '\u000C' -> append("\\f")
            '\n' -> append("\\n")
            '\r' -> append("\\r")
            '\t' -> append("\\t")
            else -> if (ch.code < 0x20) {
                append("\\u")
                append(ch.code.toString(16).padStart(4, '0'))
            } else {
                append(ch)
            }
        }
    }
    append('"')
}

object AutomationJson {
    private const val MAX_DEPTH = 64

    fun parse(text: String): JsonValue {
        val parser = Parser(text)
        val value = parser.parseValue(0)
        parser.skipWhitespace()
        if (!parser.eof()) {
            throw IllegalArgumentException("Unexpected trailing JSON content at offset ${parser.pos}")
        }
        return value
    }

    fun parseObject(text: String): JsonObject =
        parse(text) as? JsonObject ?: throw IllegalArgumentException("Expected JSON object")

    private class Parser(private val src: String) {
        var pos: Int = 0

        fun eof(): Boolean = pos >= src.length

        fun skipWhitespace() {
            while (pos < src.length) {
                when (src[pos]) {
                    ' ', '\t', '\r', '\n' -> pos++
                    else -> return
                }
            }
        }

        fun parseValue(depth: Int): JsonValue {
            if (depth > MAX_DEPTH) throw IllegalArgumentException("JSON nesting exceeds $MAX_DEPTH")
            skipWhitespace()
            if (eof()) throw IllegalArgumentException("Unexpected end of JSON")
            return when (src[pos]) {
                '{' -> parseObjectValue(depth + 1)
                '[' -> parseArrayValue(depth + 1)
                '"' -> JsonString(parseString())
                't' -> parseLiteral("true", JsonBool(true))
                'f' -> parseLiteral("false", JsonBool(false))
                'n' -> parseLiteral("null", JsonNull)
                '-', in '0'..'9' -> parseNumber()
                else -> throw IllegalArgumentException("Unexpected character '${src[pos]}' at offset $pos")
            }
        }

        private fun parseLiteral(expected: String, result: JsonValue): JsonValue {
            if (!src.startsWith(expected, pos)) {
                throw IllegalArgumentException("Expected '$expected' at offset $pos")
            }
            pos += expected.length
            return result
        }

        private fun parseObjectValue(depth: Int): JsonObject {
            pos++ // '{'
            skipWhitespace()
            val map = LinkedHashMap<String, JsonValue>()
            if (!eof() && src[pos] == '}') {
                pos++
                return JsonObject(map)
            }
            while (true) {
                skipWhitespace()
                if (eof() || src[pos] != '"') {
                    throw IllegalArgumentException("Expected object key string at offset $pos")
                }
                val key = parseString()
                skipWhitespace()
                if (eof() || src[pos] != ':') {
                    throw IllegalArgumentException("Expected ':' after key at offset $pos")
                }
                pos++
                map[key] = parseValue(depth)
                skipWhitespace()
                if (eof()) throw IllegalArgumentException("Unterminated JSON object")
                when (src[pos]) {
                    ',' -> pos++
                    '}' -> {
                        pos++
                        return JsonObject(map)
                    }
                    else -> throw IllegalArgumentException("Expected ',' or '}' at offset $pos")
                }
            }
        }

        private fun parseArrayValue(depth: Int): JsonArray {
            pos++ // '['
            skipWhitespace()
            val items = mutableListOf<JsonValue>()
            if (!eof() && src[pos] == ']') {
                pos++
                return JsonArray(items)
            }
            while (true) {
                items.add(parseValue(depth))
                skipWhitespace()
                if (eof()) throw IllegalArgumentException("Unterminated JSON array")
                when (src[pos]) {
                    ',' -> pos++
                    ']' -> {
                        pos++
                        return JsonArray(items)
                    }
                    else -> throw IllegalArgumentException("Expected ',' or ']' at offset $pos")
                }
            }
        }

        private fun parseString(): String {
            pos++ // '"'
            val out = StringBuilder()
            while (pos < src.length) {
                val ch = src[pos++]
                when {
                    ch == '"' -> return out.toString()
                    ch == '\\' -> {
                        if (eof()) throw IllegalArgumentException("Unterminated escape sequence")
                        when (val esc = src[pos++]) {
                            '"' -> out.append('"')
                            '\\' -> out.append('\\')
                            '/' -> out.append('/')
                            'b' -> out.append('\b')
                            'f' -> out.append('\u000C')
                            'n' -> out.append('\n')
                            'r' -> out.append('\r')
                            't' -> out.append('\t')
                            'u' -> {
                                if (pos + 4 > src.length) {
                                    throw IllegalArgumentException("Incomplete \\u escape at offset $pos")
                                }
                                val hex = src.substring(pos, pos + 4)
                                val code = hex.toIntOrNull(16)
                                    ?: throw IllegalArgumentException("Invalid \\u escape '\\u$hex'")
                                pos += 4
                                out.append(code.toChar())
                            }
                            else -> throw IllegalArgumentException("Invalid JSON escape '\\$esc'")
                        }
                    }
                    ch.code < 0x20 -> throw IllegalArgumentException("Unescaped control char U+${ch.code.toString(16)}")
                    else -> out.append(ch)
                }
            }
            throw IllegalArgumentException("Unterminated JSON string")
        }

        private fun parseNumber(): JsonNumber {
            val start = pos
            if (src[pos] == '-') pos++
            if (eof()) throw IllegalArgumentException("Invalid JSON number at offset $start")
            if (src[pos] == '0') {
                pos++
            } else if (src[pos] in '1'..'9') {
                while (pos < src.length && src[pos] in '0'..'9') pos++
            } else {
                throw IllegalArgumentException("Invalid JSON number at offset $start")
            }
            var isFloat = false
            if (pos < src.length && src[pos] == '.') {
                isFloat = true
                pos++
                if (pos >= src.length || src[pos] !in '0'..'9') {
                    throw IllegalArgumentException("Invalid decimal fraction at offset $start")
                }
                while (pos < src.length && src[pos] in '0'..'9') pos++
            }
            if (pos < src.length && (src[pos] == 'e' || src[pos] == 'E')) {
                isFloat = true
                pos++
                if (pos < src.length && (src[pos] == '+' || src[pos] == '-')) pos++
                if (pos >= src.length || src[pos] !in '0'..'9') {
                    throw IllegalArgumentException("Invalid exponent at offset $start")
                }
                while (pos < src.length && src[pos] in '0'..'9') pos++
            }
            val raw = src.substring(start, pos)
            val longVal = if (!isFloat) raw.toLongOrNull() else null
            val doubleVal = raw.toDoubleOrNull()
                ?: throw IllegalArgumentException("Number out of range: $raw")
            if (!doubleVal.isFinite()) throw IllegalArgumentException("Non-finite JSON number: $raw")
            return JsonNumber(raw, doubleVal, longVal)
        }
    }
}
