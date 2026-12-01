//go:build windows

package telemetry

import (
	"image"
	"image/color"
	"runtime"
	"strings"
	"syscall"
	"unsafe"

	"golang.org/x/sys/windows"
)

const (
	shgfiIcon               = 0x000000100
	shgfiLargeIcon          = 0x000000000
	shgfiSmallIcon          = 0x000000001
	biRGB                   = 0
	dibRGBColors            = 0
	coinitApartmentThreaded = 0x2
	coinitDisableOle1DDE    = 0x4
)

type winSHFileInfoW struct {
	HIcon         uintptr
	IIcon         int32
	DwAttributes  uint32
	SzDisplayName [260]uint16
	SzTypeName    [80]uint16
}

type winIconInfo struct {
	FIcon    int32
	XHotspot uint32
	YHotspot uint32
	HbmMask  uintptr
	HbmColor uintptr
}

type winBitmap struct {
	BmType       int32
	BmWidth      int32
	BmHeight     int32
	BmWidthBytes int32
	BmPlanes     uint16
	BmBitsPixel  uint16
	BmBits       uintptr
}

type winBitmapInfoHeader struct {
	BiSize          uint32
	BiWidth         int32
	BiHeight        int32
	BiPlanes        uint16
	BiBitCount      uint16
	BiCompression   uint32
	BiSizeImage     uint32
	BiXPelsPerMeter int32
	BiYPelsPerMeter int32
	BiClrUsed       uint32
	BiClrImportant  uint32
}

var (
	shell32Icons      = windows.NewLazySystemDLL("shell32.dll")
	user32Icons       = windows.NewLazySystemDLL("user32.dll")
	gdi32Icons        = windows.NewLazySystemDLL("gdi32.dll")
	ole32Icons        = windows.NewLazySystemDLL("ole32.dll")
	procExtractIconEx = shell32Icons.NewProc("ExtractIconExW")
	procSHGetFileInfo = shell32Icons.NewProc("SHGetFileInfoW")
	procCoInitEx      = ole32Icons.NewProc("CoInitializeEx")
	procCoUninit      = ole32Icons.NewProc("CoUninitialize")
	procDestroyIcon   = user32Icons.NewProc("DestroyIcon")
	procGetIconInfo   = user32Icons.NewProc("GetIconInfo")
	procGetDC         = user32Icons.NewProc("GetDC")
	procReleaseDC     = user32Icons.NewProc("ReleaseDC")
	procGetObjectW    = gdi32Icons.NewProc("GetObjectW")
	procGetDIBits     = gdi32Icons.NewProc("GetDIBits")
	procDeleteObject  = gdi32Icons.NewProc("DeleteObject")
)

func resolveProcessIcon(_, exePath string) string {
	exePath = strings.TrimSpace(exePath)
	if exePath == "" {
		return ""
	}
	return cachedProcessIcon(strings.ToLower(exePath), func() string {
		return extractWindowsExeIconDataURI(exePath)
	})
}

func extractWindowsHIcon(pathPtr *uint16) uintptr {
	// Primary: ExtractIconExW reads embedded PE icon resources directly with
	// zero COM dependency, avoiding silent SHGetFileInfoW failures on worker
	// goroutines without an initialized STA apartment.
	if err := procExtractIconEx.Find(); err == nil {
		var hLarge, hSmall uintptr
		r1, _, _ := procExtractIconEx.Call(
			uintptr(unsafe.Pointer(pathPtr)),
			0,
			uintptr(unsafe.Pointer(&hLarge)),
			uintptr(unsafe.Pointer(&hSmall)),
			1,
		)
		if r1 > 0 && r1 != ^uintptr(0) {
			if hLarge != 0 {
				if hSmall != 0 {
					procDestroyIcon.Call(hSmall)
				}
				return hLarge
			}
			if hSmall != 0 {
				return hSmall
			}
		}
	}

	// Fallback: COM-guarded SHGetFileInfoW for executables without an embedded
	// resource icon (shell-associated icons).
	if err := procSHGetFileInfo.Find(); err != nil {
		return 0
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()

	comInitialized := false
	if err := procCoInitEx.Find(); err == nil {
		hr, _, _ := procCoInitEx.Call(0, coinitApartmentThreaded|coinitDisableOle1DDE)
		// S_OK (0) or S_FALSE (1) requires matching CoUninitialize.
		if hr == 0 || hr == 1 {
			comInitialized = true
		}
	}
	if comInitialized && procCoUninit.Find() == nil {
		defer procCoUninit.Call()
	}

	var shfi winSHFileInfoW
	r1, _, _ := procSHGetFileInfo.Call(
		uintptr(unsafe.Pointer(pathPtr)),
		0,
		uintptr(unsafe.Pointer(&shfi)),
		unsafe.Sizeof(shfi),
		shgfiIcon|shgfiLargeIcon,
	)
	if r1 != 0 && shfi.HIcon != 0 {
		return shfi.HIcon
	}
	r1, _, _ = procSHGetFileInfo.Call(
		uintptr(unsafe.Pointer(pathPtr)),
		0,
		uintptr(unsafe.Pointer(&shfi)),
		unsafe.Sizeof(shfi),
		shgfiIcon|shgfiSmallIcon,
	)
	if r1 != 0 && shfi.HIcon != 0 {
		return shfi.HIcon
	}
	return 0
}

func extractWindowsExeIconDataURI(exePath string) string {
	pathPtr, err := syscall.UTF16PtrFromString(exePath)
	if err != nil {
		return ""
	}
	hIcon := extractWindowsHIcon(pathPtr)
	if hIcon == 0 {
		return ""
	}
	defer procDestroyIcon.Call(hIcon)

	var ii winIconInfo
	if ok, _, _ := procGetIconInfo.Call(hIcon, uintptr(unsafe.Pointer(&ii))); ok == 0 {
		return ""
	}
	if ii.HbmMask != 0 {
		defer procDeleteObject.Call(ii.HbmMask)
	}
	if ii.HbmColor != 0 {
		defer procDeleteObject.Call(ii.HbmColor)
	}
	if ii.HbmColor == 0 {
		return ""
	}

	var bmp winBitmap
	if n, _, _ := procGetObjectW.Call(ii.HbmColor, unsafe.Sizeof(bmp), uintptr(unsafe.Pointer(&bmp))); n == 0 {
		return ""
	}
	w, h := int(bmp.BmWidth), int(bmp.BmHeight)
	if w <= 0 || h <= 0 || w > 256 || h > 256 {
		return ""
	}

	hdc, _, _ := procGetDC.Call(0)
	if hdc == 0 {
		return ""
	}
	defer procReleaseDC.Call(0, hdc)

	bih := winBitmapInfoHeader{
		BiSize:        uint32(unsafe.Sizeof(winBitmapInfoHeader{})),
		BiWidth:       int32(w),
		BiHeight:      -int32(h), // top-down DIB
		BiPlanes:      1,
		BiBitCount:    32,
		BiCompression: biRGB,
	}
	pixels := make([]byte, w*h*4)
	lines, _, _ := procGetDIBits.Call(
		hdc,
		ii.HbmColor,
		0,
		uintptr(h),
		uintptr(unsafe.Pointer(&pixels[0])),
		uintptr(unsafe.Pointer(&bih)),
		dibRGBColors,
	)
	if lines == 0 {
		return ""
	}

	hasAlpha := false
	for i := 3; i < len(pixels); i += 4 {
		if pixels[i] != 0 {
			hasAlpha = true
			break
		}
	}

	var maskPixels []byte
	if !hasAlpha && ii.HbmMask != 0 {
		maskPixels = make([]byte, w*h*4)
		mBih := bih
		if mLines, _, _ := procGetDIBits.Call(
			hdc,
			ii.HbmMask,
			0,
			uintptr(h),
			uintptr(unsafe.Pointer(&maskPixels[0])),
			uintptr(unsafe.Pointer(&mBih)),
			dibRGBColors,
		); mLines == 0 {
			maskPixels = nil
		}
	}

	img := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			off := (y*w + x) * 4
			b, g, r, a := pixels[off], pixels[off+1], pixels[off+2], pixels[off+3]
			if !hasAlpha {
				if maskPixels != nil && maskPixels[off] != 0 {
					a = 0
				} else {
					a = 255
				}
			}
			img.SetNRGBA(x, y, color.NRGBA{R: r, G: g, B: b, A: a})
		}
	}
	if w > 48 || h > 48 {
		img = downscaleIconImage(img, targetIconPx)
	}
	return encodeRGBAImageToDataURI(img)
}

func recordProcessMemoryHint(name string, rss uint64) {
	if strings.EqualFold(strings.TrimSpace(name), "Memory Compression") && rss > 0 {
		setWinMemoryCompressionBytes(rss)
	}
}
