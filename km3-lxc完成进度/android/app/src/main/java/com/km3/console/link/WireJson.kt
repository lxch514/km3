package com.km3.console.link

import com.km3.console.security.StrictJson

/** Strict JSON without Android JSONObject stubs; numeric tokens never pass through Double. */
internal object WireJson {
    fun parse(text: String): Map<String, Any?> = objectValue(StrictJson.parse(text))
    @Suppress("UNCHECKED_CAST")
    fun objectValue(value: Any?): Map<String, Any?> = value as? Map<String, Any?> ?: error("需要 JSON 对象")
    fun string(value: Any?): String? = value as? String
    fun integer(value: Any?): Long? = when (value) {
        is StrictJson.Number -> value.token.toLongOrNull()
        is Number -> value.toLong()
        else -> null
    }
    fun array(value: Any?): List<Any?> = value as? List<*> ?: emptyList()
    fun encode(value: Any?): String = when (value) {
        null -> "null"
        is String -> quote(value)
        is StrictJson.Number -> value.token
        is Boolean, is Byte, is Short, is Int, is Long -> value.toString()
        is Float -> { require(value.isFinite()); value.toString() }
        is Double -> { require(value.isFinite()); value.toString() }
        is Map<*, *> -> value.entries.joinToString(",", "{", "}") { quote(it.key as String) + ":" + encode(it.value) }
        is Iterable<*> -> value.joinToString(",", "[", "]") { encode(it) }
        else -> error("不支持的 JSON 值")
    }
    private fun quote(text: String): String = buildString {
        StrictJson.validateUnicode(text)
        append('"')
        text.forEach { c -> when (c) {
            '"' -> append("\\\"")
            '\\' -> append("\\\\")
            '\n' -> append("\\n")
            '\r' -> append("\\r")
            '\t' -> append("\\t")
            else -> if (c < ' ') append("\\u" + c.code.toString(16).padStart(4, '0')) else append(c)
        } }
        append('"')
    }
}
