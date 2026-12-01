package dev.icepie.rdev;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import org.json.JSONObject;
import org.junit.Test;

import java.util.List;
import java.util.Map;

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

    @Test
    public void parsesRootPsThermalsAndGpuOutput() {
        String ps = "PID PPID USER RSS %CPU S NAME ARGS\n"
            + "1 0 root 4096 0.1 S init /system/bin/init\n"
            + "5683 1044 u0_a341 125368 12.5 R dev.icepie.rdev dev.icepie.rdev\n"
            + "8001 1044 u0_a210 240000 3.2 S com.tencent.mm com.tencent.mm\n";
        List<JSONObject> rows = AndroidTelemetryCollector.parseAndroidRootPsOutput(ps, 6L * 1024 * 1024 * 1024);
        assertEquals(3, rows.size());
        assertEquals(5683, rows.get(0).optInt("pid"));
        assertEquals(1044, rows.get(0).optInt("ppid"));
        assertEquals("dev.icepie.rdev", rows.get(0).optString("name"));
        assertEquals("Running", rows.get(0).optString("state"));
        assertEquals(12.5, rows.get(0).optDouble("cpuPct"), 0.01);
        assertTrue(AndroidTelemetryCollector.looksLikePackageName("com.tencent.mm"));
        assertFalse(AndroidTelemetryCollector.looksLikePackageName("[kworker/0:1]"));

        String thermalOut = "T:cpu-0-0-usr=48500\nT:gpuss-0-usr=51200\nT:battery=342\nG:Adreno=37 %\n";
        Map<String, Double> temps = AndroidTelemetryCollector.parseRootThermalLines(thermalOut);
        assertEquals(48.5, temps.get("cpu"), 0.01);
        assertEquals(51.2, temps.get("gpu"), 0.01);
        assertEquals(34.2, temps.get("battery"), 0.01);
        double[] gpu = AndroidTelemetryCollector.parseRootGpuLine(thermalOut);
        assertNotNull(gpu);
        assertEquals(37.0, gpu[0], 0.01);
        assertEquals(1.0, gpu[1], 0.01);
    }
}
