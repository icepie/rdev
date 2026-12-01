package dev.icepie.rdev;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import org.json.JSONObject;
import org.junit.Test;

import java.util.Arrays;
import java.util.List;

public class AndroidRootManagerTest {
    @Test
    public void mergesAccessibilityServicesWithoutOverwritingExisting() {
        List<String> desired = Arrays.asList(
            "dev.icepie.rdev/dev.icepie.rdev.RDevAccessibilityService",
            "dev.icepie.rdev/org.autojs.autojs.core.accessibility.AccessibilityService"
        );
        // Empty / "null" setting -> adds both
        assertEquals(
            "dev.icepie.rdev/dev.icepie.rdev.RDevAccessibilityService:dev.icepie.rdev/org.autojs.autojs.core.accessibility.AccessibilityService",
            AndroidRootManager.mergeAccessibilityServices("null\n", desired)
        );
        // Preserves existing third-party service and deduplicates shorthand ".RDevAccessibilityService"
        assertEquals(
            "com.example.other/.Service:dev.icepie.rdev/.RDevAccessibilityService:dev.icepie.rdev/org.autojs.autojs.core.accessibility.AccessibilityService",
            AndroidRootManager.mergeAccessibilityServices(
                "com.example.other/.Service:dev.icepie.rdev/.RDevAccessibilityService",
                desired
            )
        );
        // Already contains both -> returns null (no-op)
        assertNull(AndroidRootManager.mergeAccessibilityServices(
            "com.example.other/.Service:dev.icepie.rdev/.RDevAccessibilityService:dev.icepie.rdev/org.autojs.autojs.core.accessibility.AccessibilityService",
            desired
        ));
    }

    @Test
    public void escapesShellArgumentsSafely() {
        assertEquals("'hello world'", AndroidRootManager.shellQuote("hello world"));
        assertEquals("'a'\"'\"'b;rm -rf /'", AndroidRootManager.shellQuote("a'b;rm -rf /"));
        assertEquals("''", AndroidRootManager.shellQuote(""));
    }

    @Test
    public void verifiesRfc8032Ed25519TestVectorAndRejectsTampering() {
        // RFC 8032 Section 7.1 TEST 1 (empty message)
        byte[] pub = hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        byte[] sig = hex(
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                + "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
        );
        assertTrue(Ed25519Verify.verify(pub, new byte[0], sig));
        assertFalse(Ed25519Verify.verify(pub, new byte[]{1}, sig));

        byte[] tamperedSig = sig.clone();
        tamperedSig[0] ^= 0x01;
        assertFalse(Ed25519Verify.verify(pub, new byte[0], tamperedSig));

        // RFC 8032 Section 7.1 TEST 2 (1-byte message 0x72)
        byte[] pub2 = hex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
        byte[] sig2 = hex(
            "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                + "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"
        );
        assertTrue(Ed25519Verify.verify(pub2, new byte[]{0x72}, sig2));
        assertFalse(Ed25519Verify.verify(pub2, new byte[]{0x73}, sig2));
    }

    @Test
    public void normalizesVersionsAndServerUrlsForRootUpdater() {
        assertEquals("0.2.167", AndroidRootUpdater.normalizeVersion("android/v0.2.167"));
        assertEquals("0.2.168", AndroidRootUpdater.normalizeVersion("v0.2.168-dirty"));
        assertEquals("dev", AndroidRootUpdater.normalizeVersion("main"));

        assertTrue(AndroidRootUpdater.newerVersion("v0.2.168", "android/0.2.167"));
        assertFalse(AndroidRootUpdater.newerVersion("v0.2.167", "android/0.2.167"));
        assertFalse(AndroidRootUpdater.newerVersion("v0.2.166", "android/0.2.167"));

        assertEquals("https://r.geofun.cn", AndroidRootUpdater.normalizeHttpBase("wss://r.geofun.cn/ws"));
        assertEquals("http://192.168.1.44:8480", AndroidRootUpdater.normalizeHttpBase("ws://192.168.1.44:8480/ws"));
        assertNull(AndroidRootUpdater.normalizeHttpBase("tcp://r.geofun.cn:8481"));
    }

    @Test
    public void parsesRootFileListingLines() {
        String out = "d\t4096 1700000000\tapp\n"
            + "f\t12345 1700000100\tbuild.prop\n"
            + "d\t4096 1700000200\tAAA\n";
        List<JSONObject> entries = AndroidFileManager.parseRootListLines("/system", out);
        assertEquals(3, entries.size());
        assertEquals("AAA", entries.get(0).optString("name"));
        assertTrue(entries.get(0).optBoolean("isDir"));
        assertEquals("/system/AAA", entries.get(0).optString("path"));
        assertEquals("app", entries.get(1).optString("name"));
        assertEquals("build.prop", entries.get(2).optString("name"));
        assertFalse(entries.get(2).optBoolean("isDir"));
        assertEquals(12345L, entries.get(2).optLong("size"));
        assertNotNull(entries.get(2).optString("modTime"));
    }

    private static byte[] hex(String s) {
        int n = s.length() / 2;
        byte[] out = new byte[n];
        for (int i = 0; i < n; i++) {
            out[i] = (byte) Integer.parseInt(s.substring(i * 2, i * 2 + 2), 16);
        }
        return out;
    }
}
