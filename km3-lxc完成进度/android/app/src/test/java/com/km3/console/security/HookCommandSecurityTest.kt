/**
 * @file HookCommandSecurityTest.kt
 * @brief 吊点命令的签名前校验：键集固定、整数步、签名前不改写参数。
 * @hardware 无，JVM 单测
 * @note 只走纯协议层，不签名也不发送。
 */
package com.km3.console.security

import org.junit.Assert.assertThrows
import org.junit.Test

class HookCommandSecurityTest {

    private fun json(params: Map<String, String>, type: String = "suspension.set_position"): String {
        fun quote(value: String) = "\"" + value.replace("\\", "\\\\").replace("\"", "\\\"") + "\""
        val body = params.entries.joinToString(",", "{", "}") { quote(it.key) + ":" + quote(it.value) }
        return "{\"command_id\":\"c1\",\"command_seq\":\"1\",\"command_type\":" + quote(type) +
            ",\"device_id\":\"km3\",\"key_id\":\"" + "a".repeat(64) + "\",\"params\":" + body +
            ",\"priority\":3,\"timeout_ms\":15000,\"ts\":\"2026-11-26T00:00:00Z\"}"
    }

    @Test
    fun acceptsIntegerStepsIncludingNegativeTargets() {
        for (steps in listOf("-8000", "0", "12000")) {
            CommandSecurity.canonicalCommandJson(json(mapOf("target_id" to "hook.main", "position_steps" to steps)))
        }
    }

    @Test
    fun rejectsWrongKeySets() {
        for (params in listOf(
            mapOf("target_id" to "hook.main", "position" to "10"),
            mapOf("target_id" to "hook.main", "position_steps" to "10", "speed" to "1"),
            mapOf("position_steps" to "10"),
            mapOf("target_id" to "", "position_steps" to "10"),
        )) {
            assertThrows(params.toString(), IllegalArgumentException::class.java) {
                CommandSecurity.canonicalCommandJson(json(params))
            }
        }
    }

    @Test
    fun rejectsNonIntegerOrOverflowingSteps() {
        for (steps in listOf("1.0", "1e3", "+5", "", " 10", "12 0", "12345678901")) {
            assertThrows(steps, IllegalArgumentException::class.java) {
                CommandSecurity.canonicalCommandJson(json(mapOf("target_id" to "hook.main", "position_steps" to steps)))
            }
        }
    }
}
