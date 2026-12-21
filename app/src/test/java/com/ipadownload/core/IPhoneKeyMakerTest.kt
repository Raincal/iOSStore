package com.ipadownload.core

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class IPhoneKeyMakerTest {
    @Test
    fun parseStepMapsKnownNamesAndIgnoresUnknown() {
        assertEquals(IPhoneKeyMaker.Step.Connect, IPhoneKeyMaker.parseStep("connect"))
        assertEquals(IPhoneKeyMaker.Step.Connected, IPhoneKeyMaker.parseStep("connected"))
        assertEquals(IPhoneKeyMaker.Step.Upload, IPhoneKeyMaker.parseStep("upload"))
        assertEquals(IPhoneKeyMaker.Step.Identify, IPhoneKeyMaker.parseStep("identify"))
        assertEquals(IPhoneKeyMaker.Step.FindApp, IPhoneKeyMaker.parseStep("find_app"))
        assertEquals(IPhoneKeyMaker.Step.FoundApp, IPhoneKeyMaker.parseStep("found_app"))
        assertEquals(IPhoneKeyMaker.Step.RestartFairPlay, IPhoneKeyMaker.parseStep("restart_fairplay"))
        assertEquals(IPhoneKeyMaker.Step.ReadKey, IPhoneKeyMaker.parseStep("read_key"))
        assertEquals(IPhoneKeyMaker.Step.Cleanup, IPhoneKeyMaker.parseStep("cleanup"))
        assertNull(IPhoneKeyMaker.parseStep("unknown"))
    }

    @Test
    fun parsePortDefaultsBlankAndRejectsOutOfRange() {
        assertEquals(22, IPhoneKeyMaker.parsePort(""))
        assertEquals(22, IPhoneKeyMaker.parsePort("   "))
        assertEquals(2222, IPhoneKeyMaker.parsePort("2222"))
        assertEquals(1, IPhoneKeyMaker.parsePort("1"))
        assertEquals(65535, IPhoneKeyMaker.parsePort("65535"))
        assertNull(IPhoneKeyMaker.parsePort("0"))
        assertNull(IPhoneKeyMaker.parsePort("65536"))
        assertNull(IPhoneKeyMaker.parsePort("99999"))
        assertNull(IPhoneKeyMaker.parsePort("abc"))
    }

    @Test
    fun parseHexCredentialDecodes16Bytes() {
        val bytes = IPhoneKeyMaker.parseHexCredential("00112233445566778899aabbccddeeff")
        assertArrayEquals(
            byteArrayOf(
                0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                0x88.toByte(), 0x99.toByte(), 0xaa.toByte(), 0xbb.toByte(),
                0xcc.toByte(), 0xdd.toByte(), 0xee.toByte(), 0xff.toByte(),
            ),
            bytes,
        )
    }

    @Test(expected = IllegalArgumentException::class)
    fun parseHexCredentialRejectsWrongLength() {
        IPhoneKeyMaker.parseHexCredential("001122")
    }

    @Test
    fun classifyErrorMapsSshAndSudoMessages() {
        assertEquals(
            IPhoneKeyMaker.ErrorKind.Login,
            IPhoneKeyMaker.classifyError("ssh handshake: ssh: unable to authenticate, attempted methods [none password]"),
        )
        assertEquals(
            IPhoneKeyMaker.ErrorKind.Reach,
            IPhoneKeyMaker.classifyError("dial 192.168.1.20:22: connect: connection refused"),
        )
        assertEquals(
            IPhoneKeyMaker.ErrorKind.Reach,
            IPhoneKeyMaker.classifyError("dial 192.168.1.20:22: i/o timeout"),
        )
        assertEquals(
            IPhoneKeyMaker.ErrorKind.Sudo,
            IPhoneKeyMaker.classifyError("device command failed: sudo: 1 incorrect password attempt"),
        )
        assertEquals(
            IPhoneKeyMaker.ErrorKind.Other,
            IPhoneKeyMaker.classifyError("no installed App Store app has a supported license"),
        )
    }
}
