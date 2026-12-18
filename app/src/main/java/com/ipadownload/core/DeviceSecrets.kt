package com.ipadownload.core

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import java.security.KeyStore
import java.security.SecureRandom
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/**
 * Per-installation secrets for the native engine:
 *  - a stable 6-byte hardware identity (Apple's Store "GUID"; Android apps cannot read MACs),
 *  - the passphrase of the engine's encrypted credential file, wrapped by an Android Keystore key.
 */
class DeviceSecrets(context: Context) {
    private val prefs = context.getSharedPreferences("device_secrets", Context.MODE_PRIVATE)
    private val random = SecureRandom()

    val hardwareMac: String
        @Synchronized get() {
            prefs.getString(KEY_MAC, null)?.let { return it }
            val bytes = ByteArray(6).also(random::nextBytes)
            // Unicast, universally administered, like a real interface address.
            bytes[0] = (bytes[0].toInt() and 0xFC).toByte()
            if (bytes.all { it.toInt() == 0 }) bytes[5] = 1
            val value = bytes.joinToString("") { "%02X".format(it) }
            prefs.edit().putString(KEY_MAC, value).apply()
            return value
        }

    val credentialPassphrase: String
        @Synchronized get() {
            val stored = prefs.getString(KEY_PASSPHRASE, null)
            if (stored != null) {
                runCatching { return decrypt(stored) }
                // The Keystore key is gone (e.g. restored device); credentials must be re-entered.
                prefs.edit().remove(KEY_PASSPHRASE).apply()
            }
            val bytes = ByteArray(32).also(random::nextBytes)
            val passphrase = Base64.encodeToString(bytes, Base64.NO_WRAP)
            prefs.edit().putString(KEY_PASSPHRASE, encrypt(passphrase)).apply()
            return passphrase
        }

    /** True when the passphrase had to be regenerated, so the old credential file is unreadable. */
    fun hasPassphrase(): Boolean = prefs.contains(KEY_PASSPHRASE)

    private fun key(): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (store.getKey(ALIAS, null) as? SecretKey)?.let { return it }
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
        generator.init(
            KeyGenParameterSpec.Builder(ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build()
        )
        return generator.generateKey()
    }

    private fun encrypt(text: String): String {
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key())
        val sealed = cipher.iv + cipher.doFinal(text.toByteArray())
        return Base64.encodeToString(sealed, Base64.NO_WRAP)
    }

    private fun decrypt(value: String): String {
        val sealed = Base64.decode(value, Base64.NO_WRAP)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, sealed, 0, 12))
        return String(cipher.doFinal(sealed, 12, sealed.size - 12))
    }

    private companion object {
        const val KEY_MAC = "hardware_mac"
        const val KEY_PASSPHRASE = "credential_passphrase"
        const val ALIAS = "ipadownload.credentials"
    }
}
