package dev.icepie.rdev;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;

import org.junit.Test;

public class AndroidTelemetryCollectorTest {
    @Test
    public void mapsAbiAndHostModelCleanly() {
        assertEquals("arm64", AndroidTelemetryCollector.canonicalAbi("arm64-v8a"));
        assertEquals("armv7", AndroidTelemetryCollector.canonicalAbi("armeabi-v7a"));
        assertEquals("amd64", AndroidTelemetryCollector.canonicalAbi("x86_64"));
        assertEquals("Google Pixel 8", AndroidTelemetryCollector.buildHostModel("Google", "Pixel 8"));
        assertEquals("Google Pixel 8", AndroidTelemetryCollector.buildHostModel("Google", "Google Pixel 8"));
    }

    @Test
    public void clampsIntervalAndParsesProcStat() {
        assertEquals(1_000L, AndroidTelemetryCollector.clampIntervalMs(200));
        assertEquals(2_000L, AndroidTelemetryCollector.clampIntervalMs(2_000));
        assertEquals(60_000L, AndroidTelemetryCollector.clampIntervalMs(120_000));

        long[] cpu = AndroidTelemetryCollector.parseProcStatCpuLine("cpu  100 20 30 800 50 0 0 0");
        assertNotNull(cpu);
        assertEquals(1000L, cpu[0]);
        assertEquals(150L, cpu[1]);
        assertNull(AndroidTelemetryCollector.parseProcStatCpuLine("intr 0 1 2"));
    }
}
