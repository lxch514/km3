/**
 * @file ControlAuthorization.kt
 * @brief 普通控制授权来源：服务器授权与台架本地授权走同一入口。
 * @hardware H30、G30 遥控器，Android
 * @note 只决定"是否放行普通命令"，不参与签名、防重放、状态新鲜度与能力校验。
 */
package com.km3.console.security

import com.km3.console.data.DeviceSummary

/** 普通控制的授权来源；换授权方式只换实现，命令路径不动。 */
interface ControlAuthorizationSource {

    /** 是否允许对 deviceId 发起普通控制。 */
    fun authorizes(deviceId: String?, role: String?, devices: List<DeviceSummary>): Boolean
}

/** 服务器授权：角色在允许集合内，且设备在服务器授权名单内。 */
class ServerAuthorizationSource : ControlAuthorizationSource {

    override fun authorizes(deviceId: String?, role: String?, devices: List<DeviceSummary>): Boolean =
        role in OPERATOR_ROLES && deviceId != null && devices.any { it.id == deviceId }

    companion object {
        /** 允许发起普通控制的角色。 */
        val OPERATOR_ROLES = setOf("operator", "admin", "superadmin")
    }
}

/** 台架本地授权：没有服务器会话时补上操作员身份，接了服务器就只认服务器角色。
 * 只补"操作员身份"这一关；设备端签名、防重放与权限检查照旧。
 */
class LocalBenchAuthorizationSource : ControlAuthorizationSource {

    /** 是否已开启；默认开启，登录服务器后 role 非空自然失效。 */
    @Volatile
    var enabled: Boolean = true

    override fun authorizes(deviceId: String?, role: String?, devices: List<DeviceSummary>): Boolean =
        enabled && deviceId != null && role == null

    /** 显式开关一次，返回开关后的状态。 */
    fun toggle(): Boolean {
        enabled = !enabled
        return enabled
    }

    /** 撤销授权：注销、换设备、改直连设置时调用。 */
    fun revoke() {
        enabled = false
    }
}

/** 服务器授权与台架授权并存：任一放行即可，接服务器后关掉台架开关便回到单一来源。 */
class CompositeAuthorizationSource(
    private val server: ServerAuthorizationSource = ServerAuthorizationSource(),
    /** 台架来源保持可见：界面要按它决定"没有会话时是否放行"。 */
    val bench: LocalBenchAuthorizationSource,
) : ControlAuthorizationSource {

    override fun authorizes(deviceId: String?, role: String?, devices: List<DeviceSummary>): Boolean =
        server.authorizes(deviceId, role, devices) || bench.authorizes(deviceId, role, devices)
}
