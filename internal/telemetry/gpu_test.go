package telemetry

import (
	"bytes"
	"context"
	"encoding/binary"
	"image"
	"image/color"
	"image/png"
	"math"
	"runtime"
	"strings"
	"testing"
)

func TestParsePDHLUIDAndAggregation(t *testing.T) {
	if got := parsePDHLUID(`pid_4212_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D`); got != "luid_0x00000000_0x00010a2b" {
		t.Fatalf("parsePDHLUID = %q, want luid_0x00000000_0x00010a2b", got)
	}
	if got := parsePDHLUID(`invalid_instance`); got != "" {
		t.Fatalf("parsePDHLUID(invalid) = %q, want empty", got)
	}

	samples := []pdhCounterSample{
		{instance: `pid_100_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D`, value: 22.5},
		{instance: `pid_200_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D`, value: 18.0},
		{instance: `pid_300_luid_0x00000000_0x00010A2B_phys_0_eng_1_engtype_VideoEncode`, value: 12.0},
		{instance: `pid_400_luid_0x00000000_0x00009999_phys_0_eng_0_engtype_3D`, value: 120.0},
		{instance: `pid_500_luid_0x00000000_0x00010A2B_phys_0_eng_2_engtype_Copy`, value: math.NaN()},
	}
	usage := aggregatePDHGPUEngine(samples)
	if got := usage["luid_0x00000000_0x00010a2b"]; got != 40.5 {
		t.Fatalf("usage[0x10a2b] = %v, want 40.5", got)
	}
	if got := usage["luid_0x00000000_0x00009999"]; got != 100 {
		t.Fatalf("usage[0x9999] = %v, want 100", got)
	}

	procGPU := aggregatePDHProcessGPU(samples)
	if procGPU[100] != 22.5 || procGPU[300] != 12 || procGPU[400] != 100 {
		t.Fatalf("aggregatePDHProcessGPU unexpected: %+v", procGPU)
	}

	mem := aggregatePDHAdapterMemory([]pdhCounterSample{
		{instance: `luid_0x00000000_0x00010A2B_phys_0`, value: 2147483648},
	})
	if got := mem["luid_0x00000000_0x00010a2b"]; got != 2048 {
		t.Fatalf("mem[0x10a2b] = %v, want 2048", got)
	}
}

func TestCombineWinGPUMemoryAndThermalZones(t *testing.T) {
	// Discrete GPU keeps dedicated budget and usage.
	tot, used := combineWinGPUMemory(12288, 16384, 3072, 512)
	if tot != 12288 || used != 3072 {
		t.Fatalf("dGPU combine = (%v, %v), want (12288, 3072)", tot, used)
	}
	// Integrated GPU combines dedicated + shared memory.
	tot, used = combineWinGPUMemory(128, 8192, 64, 1024)
	if tot != 8320 || used != 1088 {
		t.Fatalf("iGPU combine = (%v, %v), want (8320, 1088)", tot, used)
	}

	zones, gpuT := parsePDHThermalZones([]pdhCounterSample{
		{instance: `\_TZ.THRM`, value: 3152},   // 315.2 K -> 42.05 C
		{instance: `\_TZ.GFX0`, value: 3281.5}, // 328.15 K -> 55.0 C
		{instance: `\_TZ.BAD`, value: 99999},   // out of range
	})
	if zones[`\_TZ.THRM`] != 42.05 || zones[`\_TZ.GFX0`] != 55 || gpuT != 55 {
		t.Fatalf("parsePDHThermalZones = (%+v, %v)", zones, gpuT)
	}
}

func TestParseDRMFDInfoAndPSIAndNvidiaSMI(t *testing.T) {
	fdinfo := `pos:	0
flags:	02100002
drm-driver:	amdgpu
drm-client-id:	42
drm-pdev:	0000:03:00.0
drm-engine-gfx:	1500000000 ns
drm-engine-capacity-gfx:	1
drm-cycles-vcn:	5000
drm-total-cycles-vcn:	10000
`
	rec, ok := parseDRMFDInfo(fdinfo)
	if !ok || rec.pdev != "0000:03:00.0" || rec.clientID != "42" {
		t.Fatalf("parseDRMFDInfo = (%+v, %v)", rec, ok)
	}
	if rec.engines["gfx"].ns != 1500000000 || rec.engines["vcn"].cycles != 5000 || rec.engines["vcn"].total != 10000 {
		t.Fatalf("unexpected engines: %+v", rec.engines)
	}

	psi, ok := parseLinuxMemoryPSI("some avg10=14.25 avg60=5.10 avg300=1.00 total=12345\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n")
	if !ok || psi != 14.25 {
		t.Fatalf("parseLinuxMemoryPSI = (%v, %v), want (14.25, true)", psi, ok)
	}

	smi := parseNvidiaSMICSV("0, NVIDIA GeForce RTX 4090, 42, 6144, 24564, 58, 210.50\n")
	if len(smi) != 1 || smi[0].Name != "NVIDIA GeForce RTX 4090" || smi[0].UsagePct != 42 || smi[0].MemUsedMB != 6144 || smi[0].TempC != 58 || smi[0].PowerW != 210.5 {
		t.Fatalf("parseNvidiaSMICSV = %+v", smi)
	}

	if pid, ok := parseIOUserClientCreatorPID("pid 1234, WindowServer"); !ok || pid != 1234 {
		t.Fatalf("parseIOUserClientCreatorPID = (%d, %v), want (1234, true)", pid, ok)
	}
}

func TestParseIOAcceleratorGPUs(t *testing.T) {
	sample := `
+-o AGXAcceleratorG15S  <class AGXAcceleratorG15S, id 0x100000412, registered, matched, active, busy 0 (5 ms), retain 42>
  {
    "model" = "Apple M3 Pro"
    "gpu-core-count" = 18
    "PerformanceStatistics" = {"Alloc system memory"=2147483648,"Device Utilization %"=37,"In use system memory"=1073741824,"Renderer Utilization %"=35,"Tiler Utilization %"=12}
  }
`
	gpus := parseIOAcceleratorGPUs(sample)
	if len(gpus) != 1 {
		t.Fatalf("len(gpus) = %d, want 1", len(gpus))
	}
	g := gpus[0]
	if g.Name != "Apple M3 Pro" || g.UsagePct != 37 || g.RendererPct != 35 || g.TilerPct != 12 || g.Cores != 18 || g.MemUsedMB != 1024 || g.MemTotalMB != 2048 {
		t.Fatalf("unexpected macOS GPU metric: %+v", g)
	}
}

func TestExtractICNSPNGAndXMLPlist(t *testing.T) {
	img := image.NewNRGBA(image.Rect(0, 0, 16, 16))
	img.SetNRGBA(0, 0, color.NRGBA{R: 255, G: 0, B: 128, A: 255})
	var pngBuf bytes.Buffer
	if err := png.Encode(&pngBuf, img); err != nil {
		t.Fatal(err)
	}
	pngBytes := pngBuf.Bytes()

	// Build a minimal valid .icns buffer containing an icp5 chunk.
	var icns bytes.Buffer
	icns.WriteString("icns")
	_ = binary.Write(&icns, binary.BigEndian, uint32(8+8+len(pngBytes)))
	icns.WriteString("icp5")
	_ = binary.Write(&icns, binary.BigEndian, uint32(8+len(pngBytes)))
	icns.Write(pngBytes)

	got := extractICNSPNG(icns.Bytes())
	if !bytes.Equal(got, pngBytes) {
		t.Fatalf("extractICNSPNG mismatch: got %d bytes, want %d", len(got), len(pngBytes))
	}
	uri := encodePNGIconBytes(got)
	if !strings.HasPrefix(uri, "data:image/png;base64,") {
		t.Fatalf("encodePNGIconBytes = %q", uri)
	}

	plist := `<?xml version="1.0"?><plist><dict><key>CFBundleIconFile</key><string>AppIcon</string></dict></plist>`
	if v := parseXMLPlistStringValue(plist, "CFBundleIconFile"); v != "AppIcon" {
		t.Fatalf("parseXMLPlistStringValue = %q, want AppIcon", v)
	}
}

func TestParsePMSetBattery(t *testing.T) {
	sample := `Now drawing from 'Battery Power'
 -InternalBattery-0 (id=1234567)	84%; discharging; 4:12 remaining present: true`
	pct, state, ok := parsePMSetBattery(sample)
	if !ok || pct != 84 || state != "discharging" {
		t.Fatalf("parsePMSetBattery = (%v, %q, %v), want (84, discharging, true)", pct, state, ok)
	}

	charged := `Now drawing from 'AC Power'
 -InternalBattery-0 (id=1234567)	100%; charged; 0:00 remaining present: true`
	pct, state, ok = parsePMSetBattery(charged)
	if !ok || pct != 100 || state != "full" {
		t.Fatalf("parsePMSetBattery(charged) = (%v, %q, %v), want (100, full, true)", pct, state, ok)
	}
}

func TestLocalGPUCollectorSmoke(t *testing.T) {
	c := NewCollector()
	p := c.Profile()
	m := c.Collect(LiveIntervalKey, true)
	procs := c.TopProcesses(context.Background(), 10)
	iconsFound := 0
	for _, pr := range procs {
		if pr.Icon != "" {
			iconsFound++
		}
	}
	t.Logf("os=%s profile.GPUs=%+v metrics.GPUs=%+v memWired=%d memComp=%d memPressure=%.2f(L%d) powerW=%.2f topProcs=%d iconsFound=%d",
		runtime.GOOS, p.GPUs, m.GPUs, m.MemWired, m.MemCompressed, m.MemPressure, m.MemPressureLevel, m.PowerW, len(procs), iconsFound)
	for _, g := range m.GPUs {
		if g.ID == "" || g.Name == "" {
			t.Fatalf("GPU metric missing id/name: %+v", g)
		}
		if g.UsagePct < 0 || g.UsagePct > 100 {
			t.Fatalf("GPU usage out of range: %+v", g)
		}
	}
}
