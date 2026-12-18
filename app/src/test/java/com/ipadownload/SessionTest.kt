package com.ipadownload

import com.ipadownload.core.Account
import com.ipadownload.core.AuthorizationStatus
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.atomic.AtomicInteger

class SessionTest {

    @Test
    fun ensureHydratedRestoresAccountAndAuthorizationOnceAcrossConcurrentCallers() = runBlocking {
        val saved = Account(email = "user@example.com", country = "US", storeFront = "143441")
        val savedAuth = AuthorizationStatus(available = true, bytes = 256)
        val loads = AtomicInteger(0)
        val entered = CompletableDeferred<Unit>()
        val release = CompletableDeferred<Unit>()
        var followedCountry: String? = null

        val session = Session(
            loadAccount = {
                loads.incrementAndGet()
                entered.complete(Unit)
                release.await()
                saved
            },
            loadAuthorization = { savedAuth },
            performLogin = { _, _, _, _ -> saved },
            performLogout = {},
            onAccountCountry = { followedCountry = it },
            logWarning = { _, _ -> },
        )

        assertFalse(session.hydrated.value)
        val first = async(Dispatchers.Default) { session.ensureHydrated() }
        entered.await()
        val second = async(Dispatchers.Default) { session.ensureHydrated() }
        release.complete(Unit)

        assertEquals(listOf(true, true), awaitAll(first, second))
        assertEquals(1, loads.get())
        assertTrue(session.hydrated.value)
        assertNull(session.hydrationError.value)
        assertEquals(saved, session.account.value)
        assertEquals(savedAuth, session.authorization.value)
        assertEquals("US", followedCountry)

        // Subsequent ensureHydrated calls short-circuit without touching the engine.
        assertTrue(session.ensureHydrated())
        assertEquals(1, loads.get())
    }

    @Test
    fun ensureHydratedMarksHydratedWhenNoSavedAccountExists() = runBlocking {
        val session = Session(
            loadAccount = { null },
            loadAuthorization = { AuthorizationStatus(available = false) },
            performLogin = { _, _, _, _ -> error("unused") },
            performLogout = {},
            onAccountCountry = {},
            logWarning = { _, _ -> },
        )

        assertTrue(session.ensureHydrated())
        assertTrue(session.hydrated.value)
        assertNull(session.hydrationError.value)
        assertNull(session.account.value)
    }

    @Test
    fun refreshFailureLogsErrorWithoutClearingPreviouslyLoadedAccount() = runBlocking {
        val saved = Account(email = "user@example.com", country = "CN")
        var failNext = false
        val warnings = mutableListOf<String>()

        val session = Session(
            loadAccount = {
                if (failNext) throw IllegalStateException("keychain busy")
                saved
            },
            loadAuthorization = { AuthorizationStatus(available = true) },
            performLogin = { _, _, _, _ -> saved },
            performLogout = {},
            onAccountCountry = {},
            logWarning = { msg, _ -> warnings += msg },
        )

        assertTrue(session.ensureHydrated())
        assertEquals(saved, session.account.value)

        failNext = true
        assertFalse(session.refresh())
        assertEquals(saved, session.account.value)
        assertEquals("keychain busy", session.hydrationError.value)
        assertTrue(warnings.isNotEmpty())
    }

    @Test
    fun initialHydrationFailureLeavesHydratedFalseSoRootFallsBackToSetup() = runBlocking {
        val session = Session(
            loadAccount = { throw IllegalStateException("native init failed") },
            loadAuthorization = { AuthorizationStatus() },
            performLogin = { _, _, _, _ -> error("unused") },
            performLogout = {},
            onAccountCountry = {},
            logWarning = { _, _ -> },
        )

        assertFalse(session.ensureHydrated())
        assertFalse(session.hydrated.value)
        assertNotNull(session.hydrationError.value)
        assertNull(session.account.value)
    }

    @Test
    fun staleInFlightRefreshCannotOverwriteNewerLogout() = runBlocking {
        val saved = Account(email = "user@example.com", country = "US")
        val entered = CompletableDeferred<Unit>()
        val release = CompletableDeferred<Unit>()

        val session = Session(
            loadAccount = {
                entered.complete(Unit)
                release.await()
                saved
            },
            loadAuthorization = { AuthorizationStatus(available = true) },
            performLogin = { _, _, _, _ -> saved },
            performLogout = {},
            onAccountCountry = {},
            logWarning = { _, _ -> },
        )

        val refreshJob = async(Dispatchers.Default) { session.refresh() }
        entered.await()
        session.logout()
        release.complete(Unit)
        refreshJob.await()

        assertNull(session.account.value)
        assertTrue(session.hydrated.value)
    }
}
