package com.km3.console.ui

import android.content.Context
import androidx.datastore.preferences.preferencesDataStore
import androidx.room.Room
import com.km3.console.BuildConfig
import com.km3.console.data.*
import com.km3.console.link.DeviceLink
import com.km3.console.link.ServerLink
import com.km3.console.security.*
import dagger.Module
import dagger.Provides
import dagger.hilt.InstallIn
import dagger.hilt.android.qualifiers.ApplicationContext
import dagger.hilt.components.SingletonComponent
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import javax.inject.Singleton

private val Context.consoleStore by preferencesDataStore("console-v1")

/** The sole app composition point: data/security/link components have no competing providers. */
@Module
@InstallIn(SingletonComponent::class)
object ConsoleComposition {
    @Provides @Singleton
    fun localStore(@ApplicationContext context: Context): LocalStore =
        DataStoreLocalStore(context.consoleStore, AndroidSecretCipher())

    @Provides @Singleton
    fun tickets(store: LocalStore): TicketStore = store

    @Provides @Singleton
    fun deviceLink(@ApplicationContext context: Context): DeviceLink = DeviceLink(context)

    @Provides @Singleton
    fun serverGateway(tickets: TicketStore): ServerGateway = ServerLink(tickets)

    @Provides @Singleton
    fun history(@ApplicationContext context: Context): CommandHistoryDatabase =
        Room.databaseBuilder(context, CommandHistoryDatabase::class.java, "command-history.db").build()

    /** Shared by composition and the explicitly invoked formal device acceptance test. */
    fun signingPolicy(context: Context): SigningPolicyProvider = AndroidSigningPolicyProvider(context)

    fun commandSigner(context: Context, store: LocalStore): AndroidKeystoreSigner =
        AndroidKeystoreSigner(store, policyProvider = signingPolicy(context))

    @Provides @Singleton
    fun benchAuthorization(): LocalBenchAuthorizationSource = LocalBenchAuthorizationSource()

    @Provides @Singleton
    fun repository(@ApplicationContext context: Context, direct: DeviceLink, server: ServerGateway, store: LocalStore,
                   history: CommandHistoryDatabase, bench: LocalBenchAuthorizationSource): ConsoleRepository =
        DefaultConsoleRepository(
        direct, server, store, commandSigner(context, store), AndroidConsoleClock(),
        CoroutineScope(SupervisorJob() + Dispatchers.IO), history.history(),
        debugSigner = if (BuildConfig.DEBUG) AndroidKeystoreSigner(store, "km3-debug-untrusted-v1", signingPolicy(context)) else null,
        authorization = CompositeAuthorizationSource(bench = bench),
    )
}
