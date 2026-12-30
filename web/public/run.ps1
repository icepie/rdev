# rdev-client one-click runner for Windows
# Compatible with: PowerShell 2.0+ (Win7/8/8.1/10/11)
# Uses built-in Windows/.NET facilities; no OpenSSL or external verifier required.
# Downloads and cached payloads are not authenticated by this script.
# Obtain this bootstrap and packages from sources you trust.
#
# One-liner:
#   powershell -Command "iwr -useb http://SERVER/run.ps1 | iex; RDev"
#   powershell -Command "iwr -useb http://SERVER/run.ps1 | iex; RDev -Id my-pc -Password secret"
#   powershell -Command "iwr -useb http://SERVER/run.ps1 | iex; RDev -RandomPassword"
#
# PS 2.0 (Win7/8):
#   powershell -Command "$wc=New-Object Net.WebClient; $wc.DownloadString('http://SERVER/run.ps1') | iex; RDev"

# -- TLS compat ------------------------------------------------
try {
    # Win7/PowerShell 2.0 often defaults to SSL3/TLS1.0. Force TLS1.2 before HTTPS downloads.
    [Net.ServicePointManager]::SecurityProtocol = [Enum]::ToObject([Net.SecurityProtocolType], 3072)
} catch {
    try { [Net.ServicePointManager]::SecurityProtocol = [Enum]::ToObject([Net.SecurityProtocolType], 768) } catch {}
}

# WinHTTP uses Windows SChannel directly, avoiding .NET 2.0's TLS enum limit.
function Invoke-RDevWinHttp([string]$Url) {
    $request = New-Object -ComObject WinHttp.WinHttpRequest.5.1
    $request.SetTimeouts(15000, 15000, 30000, 120000)
    $request.Open('GET', $Url, $false)
    $request.Option(9) = 2048 # TLS 1.2; never disable certificate validation
    $request.Option(12) = $false # Do not redirect HTTPS to HTTP
    $request.SetRequestHeader('User-Agent', 'rdev-runner')
    $request.Send()
    if ($request.Status -lt 200 -or $request.Status -ge 300) {
        throw "HTTP $($request.Status) downloading $Url"
    }
    return $request
}

function Get-RDevText([string]$Url) {
    $web = New-Object Net.WebClient
    try {
        $web.Headers.Add('User-Agent', 'rdev-runner')
        return $web.DownloadString($Url)
    } catch {
        return (Invoke-RDevWinHttp $Url).ResponseText
    } finally {
        $web.Dispose()
    }
}

function Save-RDevDownload([string]$Url, [string]$Out) {
    $web = New-Object Net.WebClient
    try {
        $web.Headers.Add('User-Agent', 'rdev-runner')
        $web.DownloadFile($Url, $Out)
    } catch {
        $request = Invoke-RDevWinHttp $Url
        [IO.File]::WriteAllBytes($Out, [byte[]]$request.ResponseBody)
    } finally {
        $web.Dispose()
    }
}

# ── Mirror list ─────────────────────────────────────────────
$script:Mirrors = @(
    'gh.idayer.com',
    'gh.ddlc.top',
    'gh-proxy.com',
    'ghfast.top',
    'ghproxy.net',
    'ghproxy.cc',
    'gh-proxy.net',
    'ghproxy.cfd',
    'github.moeyy.xyz',
    'hub.gitmirror.com',
    'ghproxy.1888866.xyz',
    'ghproxy.sakuramoe.dev'
)
if ($env:RDEV_MIRRORS) {
    $customMirrors = @()
    foreach ($m in ($env:RDEV_MIRRORS -split '[,\s]+')) { if ($m) { $customMirrors += $m } }
    if ($customMirrors.Count -gt 0) { $script:Mirrors = $customMirrors }
}
$script:Repo = 'icepie/rdev'

function Convert-RDevMirrorUrl([string]$Mirror, [string]$Url) {
    return "https://$Mirror/$Url"
}

function Get-RDevServerHttpBase([string]$Server) {
    $FirstAny = ''
    foreach ($Part in ($Server -split ',')) {
        $Endpoint = $Part.Trim()
        if (-not $Endpoint) { continue }
        if (-not $FirstAny) { $FirstAny = $Endpoint }
        if ($Endpoint -like 'wss://*' -or $Endpoint -like 'ws://*' -or $Endpoint -like 'http://*' -or $Endpoint -like 'https://*') {
            $FirstAny = $Endpoint
            break
        }
    }
    if (-not $FirstAny) { return '' }
    if ($FirstAny -like 'wss://*') { $Base = 'https://' + $FirstAny.Substring(6) }
    elseif ($FirstAny -like 'ws://*') { $Base = 'http://' + $FirstAny.Substring(5) }
    elseif ($FirstAny -like 'http://*' -or $FirstAny -like 'https://*') { $Base = $FirstAny }
    else { return '' }
    if ($Base -match '^(https?://[^/?#]+)') { return $Matches[1] }
    return ''
}

function Get-RDevProxyUrl([string]$Server, [string]$Asset, [string]$Tag) {
    $Base = Get-RDevServerHttpBase $Server
    if (-not $Base) { return '' }
    if (-not $Tag) { $Tag = 'latest' }
    return "$Base/download-release-proxy?asset=$([Uri]::EscapeDataString($Asset))&tag=$([Uri]::EscapeDataString($Tag))"
}

function Get-RDevReleaseUrl([string]$Server, [string]$Asset, [string]$Tag) {
    $Base = Get-RDevServerHttpBase $Server
    if (-not $Base) { return '' }
    if (-not $Tag) { $Tag = 'latest' }
    return "$Base/download-release?asset=$([Uri]::EscapeDataString($Asset))&tag=$([Uri]::EscapeDataString($Tag))"
}

function Convert-RDevSafeName([string]$Value) {
    if (-not $Value) { return 'unknown' }
    return ($Value -replace '[^A-Za-z0-9_.-]', '-')
}

function ConvertFrom-RDevJson([string]$Json) {
    if (Get-Command ConvertFrom-Json -EA SilentlyContinue) { return ($Json | ConvertFrom-Json) }
    # PowerShell 2.0 has no ConvertFrom-Json; use the Windows .NET serializer.
    Add-Type -AssemblyName System.Web.Extensions
    $Serializer = New-Object System.Web.Script.Serialization.JavaScriptSerializer
    $Serializer.MaxJsonLength = 16777216
    return $Serializer.DeserializeObject($Json)
}

function Get-RDevLatestTag([string]$Server, [string]$Asset, [bool]$ServerOnly = $false) {
    $Base = Get-RDevServerHttpBase $Server
    if ($Base) {
        try {
            $Release = ConvertFrom-RDevJson (Get-RDevText "$Base/api/release/latest?asset=$([Uri]::EscapeDataString($Asset))")
            # Older servers ignore asset and return the repository-wide tag.
            if ($Release.asset -eq $Asset -and $Release.fresh -eq $true -and $Release.tag -match '^v[0-9]+\.[0-9]+\.[0-9]+$') {
                return $Release.tag
            }
        } catch {}
    }
    if ($ServerOnly) {
        throw 'Server-only mode could not resolve the latest release from the RDev server. Specify -Version if the server hosts this exact asset.'
    }
    return Get-RDevGitHubAssetTag $Asset
}

function Get-RDevGitHubAssetTag([string]$Asset) {
    for ($Page = 1; ; $Page++) {
        $Releases = @(ConvertFrom-RDevJson (Get-RDevText "https://api.github.com/repos/$script:Repo/releases?per_page=100&page=$Page"))
        foreach ($Release in $Releases) {
            if ($Release.draft -or $Release.prerelease -or $Release.tag_name -notmatch '^v[0-9]+\.[0-9]+\.[0-9]+$') { continue }
            foreach ($Candidate in $Release.assets) {
                if ($Candidate.name -eq $Asset) { return $Release.tag_name }
            }
        }
        if ($Releases.Count -lt 100) { break }
    }
    throw "No published stable release contains $Asset. Specify -Version only if that release provides this exact client."
}

function Enter-RDevCacheLock([string]$CacheDir) {
    $Lock = "$CacheDir.lock"
    for ($i = 0; $i -lt 50; $i++) {
        try {
            New-Item -ItemType Directory -Path $Lock -ErrorAction Stop | Out-Null
            return $Lock
        } catch {
            Start-Sleep -Milliseconds 100
        }
    }
    return ''
}

function Exit-RDevCacheLock([string]$Lock) {
    if ($Lock) { Remove-Item -Recurse -Force $Lock -EA SilentlyContinue }
}

function Test-RDevCache([string]$OutPath, [string]$CacheDir, [string]$PackageKind) {
    # Keep the original package, extracting a fresh runtime on each invocation.
    try {
        Copy-Item (Join-Path $CacheDir 'payload') $OutPath -Force -ErrorAction Stop
        return (Test-RDevPackage $OutPath $PackageKind)
    } catch { return $false }
}

function Publish-RDevCache([string]$Payload, [string]$CacheDir) {
    $Lock = Enter-RDevCacheLock $CacheDir
    if (-not $Lock) { return }
    try {
        $Part = "$CacheDir.part"
        Remove-Item -Recurse -Force $Part -EA SilentlyContinue
        New-Item -ItemType Directory -Path $Part -ErrorAction Stop | Out-Null
        Copy-Item $Payload (Join-Path $Part 'payload') -ErrorAction Stop
        Remove-Item -Recurse -Force $CacheDir -EA SilentlyContinue
        Move-Item $Part $CacheDir -ErrorAction Stop
    } finally {
        Exit-RDevCacheLock $Lock
    }
}

# -- WinPTY fallback for legacy Windows -----------------------
$script:WinPTYVersion = '0.4.3'
$script:WinPTYAsset = "winpty-$script:WinPTYVersion-msvc2015.zip"
$script:WinPTYRepo = 'rprichard/winpty'
# Pinned from the official GitHub HTTPS release asset (3892280), 2375169 bytes.
# No checksum is accepted from a download server at runtime.
$script:WinPTYHash = '35a48ece2ff4acdcbc8299d4920de53eb86b1fb41e64d2fe5ae7898931bcee89'

function Test-WinPTYArchive([string]$Path) {
    try {
        $Stream = [IO.File]::OpenRead($Path)
        $Hash = [Security.Cryptography.SHA256]::Create()
        try { return ([BitConverter]::ToString($Hash.ComputeHash($Stream)).Replace('-', '').ToLowerInvariant() -eq $script:WinPTYHash) }
        finally { $Stream.Dispose(); $Hash.Dispose() }
    } catch { return $false }
}

function Get-WindowsVersion {
    $major = 0
    $build = 0
    try {
        $version = [Environment]::OSVersion.Version
        $major = [int]$version.Major
        $build = [int]$version.Build
    } catch {}
    try {
        # CurrentMajorVersionNumber and CurrentBuildNumber are not subject to
        # GetVersionEx application-manifest compatibility reporting.
        $current = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' -ErrorAction Stop
        if ($null -ne $current.CurrentMajorVersionNumber) {
            $major = [int]$current.CurrentMajorVersionNumber
        }
        if ($null -ne $current.CurrentBuildNumber) {
            $build = [int]$current.CurrentBuildNumber
        }
    } catch {}
    return @{ Major = $major; Build = $build }
}

function Requires-WinPTY {
    $version = Get-WindowsVersion
    # ConPTY was introduced in Windows 10 version 1809 (build 17763). Earlier
    # Windows 10 releases must use WinPTY for an interactive SSH terminal.
    return ($version.Major -lt 10 -or ($version.Major -eq 10 -and $version.Build -lt 17763))
}

function Expand-ZipLegacy([string]$Zip, [string]$Dest) {
    if (Test-Path $Dest) { Remove-Item -Recurse -Force $Dest -EA SilentlyContinue }
    New-Item -ItemType Directory -Force -Path $Dest | Out-Null
    try {
        Add-Type -AssemblyName System.IO.Compression.FileSystem -ErrorAction Stop
        [System.IO.Compression.ZipFile]::ExtractToDirectory($Zip, $Dest)
        return $true
    } catch {
        try {
            $sh = New-Object -ComObject Shell.Application
            $zipNs = $sh.NameSpace($Zip)
            $dstNs = $sh.NameSpace($Dest)
            if ($zipNs -and $dstNs) { $dstNs.CopyHere($zipNs.Items(), 0x14); Start-Sleep -Seconds 2; return $true }
        } catch {}
    }
    return $false
}

function Test-RDevPackage([string]$Path, [string]$PackageKind) {
    # Reject empty/error-page downloads. This is a format check, not authentication.
    try {
        $Stream = [IO.File]::OpenRead($Path)
        try {
            if ($PackageKind -eq 'exe') {
                return ($Stream.ReadByte() -eq 77 -and $Stream.ReadByte() -eq 90)
            }
            return ($Stream.ReadByte() -eq 80 -and $Stream.ReadByte() -eq 75 -and $Stream.ReadByte() -eq 3 -and $Stream.ReadByte() -eq 4)
        } finally { $Stream.Dispose() }
    } catch { return $false }
}

function Install-WinPTYIfRequired([string]$Arch, [string]$Mirror) {
    if (-not (Requires-WinPTY)) { return '' }

    Write-Host "  Legacy Windows detected, preparing WinPTY..." -ForegroundColor Cyan
    $Tmp = Join-Path $WorkDir $script:WinPTYAsset
    $CachedArchive = Join-Path $env:TEMP $script:WinPTYAsset
    if (Test-Path $CachedArchive) { Copy-Item $CachedArchive $Tmp -Force -ErrorAction Stop }
    $Base = "https://github.com/$script:WinPTYRepo/releases/download/$script:WinPTYVersion/$script:WinPTYAsset"
    $OK = Test-WinPTYArchive $Tmp
    if (-not $OK -and $Mirror -eq 'auto') {
        foreach ($M in $script:Mirrors) {
            Write-Host "  Trying WinPTY via $M..." -ForegroundColor DarkGray
            if ((Dl (Convert-RDevMirrorUrl $M $Base) $Tmp) -and (Test-WinPTYArchive $Tmp)) { $OK = $true; break }
        }
    } elseif (-not $OK -and $Mirror -ne 'none' -and $Mirror -ne '') {
        Write-Host "  Trying WinPTY via $Mirror..." -ForegroundColor DarkGray
        if ((Dl (Convert-RDevMirrorUrl $Mirror $Base) $Tmp) -and (Test-WinPTYArchive $Tmp)) { $OK = $true }
    }
    if (-not $OK) {
        Write-Host "  Trying WinPTY via github.com..." -ForegroundColor DarkGray
        if ((Dl $Base $Tmp) -and (Test-WinPTYArchive $Tmp)) { $OK = $true }
    }
    if (-not $OK) { throw 'WinPTY archive failed pinned SHA-256 verification; refusing unsigned legacy runtime.' }
    Copy-Item $Tmp $CachedArchive -Force -ErrorAction Stop
    $Extract = Join-Path $WorkDir 'winpty'
    if (-not (Expand-ZipLegacy $Tmp $Extract)) { Write-Warning "WinPTY unzip failed; falling back to pipe shell"; return '' }
    $SrcArch = if ($Arch -eq 'arm64') { 'x64' } elseif ($Arch -eq 'amd64') { 'x64' } else { 'ia32' }
    $Src = Join-Path $Extract (Join-Path $SrcArch 'bin')
    Write-Host "  OK verified WinPTY ready" -ForegroundColor Green
    return $Src
}

function Test-RDevAdministrator {
    try {
        $id = [Security.Principal.WindowsIdentity]::GetCurrent()
        $principal = New-Object Security.Principal.WindowsPrincipal($id)
        return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    } catch { return $false }
}

function Wait-RDevElevationKey {
    try {
        Write-Host "  Not running as Administrator. Press any key within 3 seconds to run elevated; waiting continues normal mode... " -NoNewline -ForegroundColor Yellow
        for ($i = 0; $i -lt 30; $i++) {
            if ([Console]::KeyAvailable) {
                [void][Console]::ReadKey($true)
                Write-Host ""
                return $true
            }
            Start-Sleep -Milliseconds 100
        }
        Write-Host ""
    } catch {}
    return $false
}

function global:RDev {
    <#
    .SYNOPSIS
    Download and run rdev-client (no install needed)

    .PARAMETER Server
    Server URL or comma-separated URL group (e.g. tcp://1.2.3.4:8081,kcp://1.2.3.4:8082,wss://example.com)

    .PARAMETER Id
    Device ID (default: short random ID)

    .PARAMETER Password
    Password for SSH auth

    .PARAMETER RandomPassword
    Generate a 21-character alphanumeric password when Password is empty

    .PARAMETER Shell
    Shell path

    .PARAMETER SshPort
    Server SSH port (for hint display)

    .PARAMETER Version
    Client version to download (default: latest)

    .PARAMETER Client
    Client flavor: go compatible client, rs performance client, or nx native CLI (default: go)

    .PARAMETER Mirror
    Download mirror: auto|none|host (default: auto)

    .PARAMETER ServerOnly
    Download the client only from the RDev server; never use mirrors or github.com
    #>
    [CmdletBinding()]
    param(
        [Parameter(Position=0)]
        [object]$Server = '{{.Server}}',

        [string]$Id = '',
        [string]$Password = '',
        [switch]$RandomPassword,
        [string]$Shell = '',
        [string]$SshPort = '',
        [string]$Version = '',
        [ValidateSet('go','rs','nx')]
        [string]$Client = 'go',
        [string]$Mirror = 'auto',
        [switch]$ServerOnly,
        [switch]$Gui
    )

    if ($Server -is [Array]) { $Server = ($Server -join ',') }
    $Server = [string]$Server
    $Server = $Server.Trim()
    if ($Server.StartsWith('{')) { $Server = '' }
    if (-not $Server) { Write-Error "Server is required"; return }

    # An explicit -Password always wins.
    if ($RandomPassword -and -not $Password) {
        $Alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789'.ToCharArray()
        $Bytes = New-Object 'System.Byte[]' 21
        $Rng = [System.Security.Cryptography.RandomNumberGenerator]::Create()
        try { $Rng.GetBytes($Bytes) } finally { $Rng.Dispose() }
        $Builder = New-Object System.Text.StringBuilder
        for ($i = 0; $i -lt 21; $i++) {
            [void]$Builder.Append($Alphabet[$Bytes[$i] % 62])
        }
        $Password = $Builder.ToString()
        Write-Host "  Password: $Password" -ForegroundColor Yellow
    }

    $Elevate = $false
    if (-not (Test-RDevAdministrator)) {
        if (Wait-RDevElevationKey) {
            $Elevate = $true
            Write-Host "  Elevation requested; will start rdev-client with UAC after download." -ForegroundColor Cyan
        } else {
            Write-Host "  Continuing in normal user mode." -ForegroundColor DarkGray
        }
    }

    # ── Detect native architecture ──────────────────────────
    # A 32-bit PowerShell process on 64-bit Windows reports x86 in
    # PROCESSOR_ARCHITECTURE; PROCESSOR_ARCHITEW6432 carries the native CPU.
    $NativeArch = $env:PROCESSOR_ARCHITEW6432
    if (-not $NativeArch) { $NativeArch = $env:PROCESSOR_ARCHITECTURE }
    switch (([string]$NativeArch).ToUpperInvariant()) {
        'ARM64' { $Arch = 'arm64' }
        'AMD64' { $Arch = 'amd64' }
        default { $Arch = '386' }
    }

    # ── Resolve version & URL ───────────────────────────────
    $WindowsVersion = Get-WindowsVersion
    $WindowsMajor = $WindowsVersion.Major
    if ($Version) { if ($Version -like 'v*') { $Tag = $Version } else { $Tag = "v$Version" } } else {
        $Tag = 'latest'
    }

    $Base = "https://github.com/$script:Repo/releases"
    if ($Client -eq 'nx') {
        if ($Arch -ne 'amd64') {
            Write-Error 'The NX native client is only published for Windows amd64.'
            return
        }
        $Asset = 'rdev-native-windows-amd64.exe'
        $PackageKind = 'exe'
    } elseif ($Client -eq 'rs') {
        if ($Arch -eq '386') {
            Write-Error 'The performance client is unavailable on 32-bit Windows; use the compatible client (omit -Client rs).'
            return
        }
        if ($WindowsMajor -gt 0 -and $WindowsMajor -lt 10) {
            $Asset = 'rdev-client-rs-windows-win7-amd64.zip'
        } elseif ($Arch -eq 'arm64') {
            $Asset = 'rdev-client-rs-windows-arm64.zip'
        } else {
            $Asset = 'rdev-client-rs-windows-amd64.zip'
        }
        $PackageKind = 'zip'
        # Releases up to v0.2.151 published this package as rdev-client-gpu-*.
        $LegacyAsset = $Asset -replace '^rdev-client-rs-', 'rdev-client-gpu-'
    } else {
        $Asset = "rdev-client-windows-$Arch.exe"
        $PackageKind = 'exe'
    }
    if ($Tag -eq 'latest') {
        try { $Tag = Get-RDevLatestTag $Server $Asset $ServerOnly.IsPresent }
        catch {
            if (-not $LegacyAsset) { Write-Error "Release resolution failed: $($_.Exception.Message)"; return }
            Write-Host "  No rdev-client-rs package published yet; using the legacy rdev-client-gpu package." -ForegroundColor DarkGray
            $Asset = $LegacyAsset
            $LegacyAsset = ''
            try { $Tag = Get-RDevLatestTag $Server $Asset $ServerOnly.IsPresent }
            catch { Write-Error "Release resolution failed: $($_.Exception.Message)"; return }
        }
    }
    # Downloads and cache must use the same immutable, asset-specific release.
    $AutoVersion = -not [bool]$Version
    $ResolvedTag = $Tag
    $SafeTag = Convert-RDevSafeName $Tag
    $CacheBase = Join-Path $env:TEMP 'rdev-cache'
    New-Item -ItemType Directory -Force -Path $CacheBase | Out-Null
    $GH_URL = "$Base/download/$Tag/$Asset"

    # ── Download helper ──────────────────────────────────────
    function Dl([string]$Url, [string]$Out) {
        try {
            Save-RDevDownload $Url $Out
            return $true
        } catch {
            Write-Host "  Download error: $($_.Exception.Message)" -ForegroundColor DarkGray
            return $false
        }
    }

    # ── Download (RDev server proxy → mirror → github) ───────
    $WorkDir = Join-Path $env:TEMP ('rdev-run-' + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $WorkDir -ErrorAction Stop | Out-Null
    try {
    $OutPath = Join-Path $WorkDir $Asset
    $OK = $false

    if ($Client -eq 'nx') {
        $ClientName = 'rdev-native'
        $CacheKey = "nx-$SafeTag-windows-$Arch-$(Convert-RDevSafeName $Asset)"
    } elseif ($Client -eq 'rs') {
        $ClientName = 'rdev-client-rs'
        $CacheKey = "rs-$SafeTag-windows-$Arch-$(Convert-RDevSafeName $Asset)"
    } else {
        $ClientName = 'rdev-client'
        $CacheKey = "go-$SafeTag-windows-$Arch-$(Convert-RDevSafeName $Asset)"
    }
    $CacheDir = Join-Path $CacheBase $CacheKey
    if (Test-RDevCache $OutPath $CacheDir $PackageKind) {
        $OK = $true
        Write-Host "  Using cached $ClientName ($ResolvedTag, windows/$Arch)." -ForegroundColor Green
    } else {
    Write-Host "  Downloading $ClientName package (windows/$Arch)..." -ForegroundColor Cyan

    # Prefer a redirect selected by the RDev server's cached speed probe. This
    # keeps the client download direct while retaining PS 2.0 compatibility.
    # -ServerOnly must avoid that redirect because it points at an external source.
    $ReleaseUrl = Get-RDevReleaseUrl $Server $Asset $Tag
    if ($ReleaseUrl -and -not $ServerOnly) {
        Write-Host "  Selecting fastest release source..." -ForegroundColor DarkGray
        if (Dl $ReleaseUrl $OutPath) {
            if (Test-RDevPackage $OutPath $PackageKind) { $OK = $true; Write-Host "  OK via measured release source" -ForegroundColor Green }
        }
        if (-not $OK) { Remove-Item $OutPath -Force -EA SilentlyContinue }
    }

    if ($Mirror -eq 'auto' -and -not $OK -and -not $ServerOnly) {
        foreach ($M in $script:Mirrors) {
            Write-Host "  Trying $M..." -ForegroundColor DarkGray
            if (Dl (Convert-RDevMirrorUrl $M $GH_URL) $OutPath) {
                if (Test-RDevPackage $OutPath $PackageKind) { $OK = $true; Write-Host "  OK via $M" -ForegroundColor Green; break }
            }
            Remove-Item $OutPath -Force -EA SilentlyContinue
        }
    } elseif ($Mirror -ne 'none' -and $Mirror -ne '' -and -not $OK -and -not $ServerOnly) {
        Write-Host "  Trying $Mirror..." -ForegroundColor DarkGray
        if (Dl (Convert-RDevMirrorUrl $Mirror $GH_URL) $OutPath) {
            if (Test-RDevPackage $OutPath $PackageKind) { $OK = $true; Write-Host "  OK via $Mirror" -ForegroundColor Green }
        }
        if (-not $OK) { Remove-Item $OutPath -Force -EA SilentlyContinue }
    }

    # Older servers may not support /download-release. Keep the streaming
    # proxy as a last-resort fallback after direct sources have failed.
    if (-not $OK) {
        $ProxyUrl = Get-RDevProxyUrl $Server $Asset $Tag
        if ($ProxyUrl) {
            Write-Host "  Trying RDev server proxy..." -ForegroundColor DarkGray
            if (Dl $ProxyUrl $OutPath) {
                if (Test-RDevPackage $OutPath $PackageKind) { $OK = $true; Write-Host "  OK via RDev server proxy" -ForegroundColor Green }
            }
            if (-not $OK) { Remove-Item $OutPath -Force -EA SilentlyContinue }
        }
    }

    if (-not $OK -and -not $ServerOnly) {
        Write-Host "  Trying github.com..." -ForegroundColor DarkGray
        if (Dl $GH_URL $OutPath) {
            if (Test-RDevPackage $OutPath $PackageKind) { $OK = $true; Write-Host "  OK via github.com" -ForegroundColor Green }
        }
    }

    if (-not $OK -and $AutoVersion -and -not $ServerOnly) {
        # A server can briefly return a stale asset tag after a GitHub release
        # changes. Re-resolve from GitHub before giving up on an automatic
        # version, instead of retrying the same 404 URL forever.
        try {
            $FallbackTag = Get-RDevGitHubAssetTag $Asset
            if ($FallbackTag -and $FallbackTag -ne $Tag) {
                $FallbackUrl = "$Base/download/$FallbackTag/$Asset"
                Write-Host "  Retrying exact asset from GitHub ($FallbackTag)..." -ForegroundColor DarkGray
                if (Dl $FallbackUrl $OutPath) {
                    if (Test-RDevPackage $OutPath $PackageKind) {
                        $OK = $true
                        $Tag = $FallbackTag
                        $ResolvedTag = $FallbackTag
                        Write-Host "  OK via GitHub exact-asset fallback" -ForegroundColor Green
                    }
                }
                if (-not $OK) { Remove-Item $OutPath -Force -EA SilentlyContinue }
            }
        } catch {
            Write-Host "  GitHub exact-asset fallback unavailable: $($_.Exception.Message)" -ForegroundColor DarkGray
        }
    }

    if (-not $OK) { throw 'No source supplied a usable release package. Check the server address, version, network or mirror settings.' }
    if ($ResolvedTag -ne $SafeTag) {
        $SafeTag = Convert-RDevSafeName $ResolvedTag
        if ($Client -eq 'nx') {
            $CacheKey = "nx-$SafeTag-windows-$Arch-$(Convert-RDevSafeName $Asset)"
        } elseif ($Client -eq 'rs') {
            $CacheKey = "rs-$SafeTag-windows-$Arch-$(Convert-RDevSafeName $Asset)"
        } else {
            $CacheKey = "go-$SafeTag-windows-$Arch-$(Convert-RDevSafeName $Asset)"
        }
        $CacheDir = Join-Path $CacheBase $CacheKey
    }
    Publish-RDevCache $OutPath $CacheDir
    }

    if ($PackageKind -eq 'zip') {
        $ExtractDir = Join-Path $WorkDir 'runtime'
        if (-not (Expand-ZipLegacy $OutPath $ExtractDir)) { Write-Error "Package unzip failed"; return }
        $Exe = Get-ChildItem -Path $ExtractDir -Recurse -Include 'rdev-client-rs.exe','rdev-client-gpu.exe' -EA SilentlyContinue | Select-Object -First 1
        if (-not $Exe) { Write-Error "Rust client executable not found in package"; return }
        $RunPath = $Exe.FullName
    } else {
        $RunPath = $OutPath
    }

    $WinPTYDir = $null
    if ($Client -ne 'nx') { $WinPTYDir = Install-WinPTYIfRequired $Arch $Mirror }

    # ── Run ──────────────────────────────────────────────────
    if ($Client -eq 'nx') {
        $A = @("--server", $Server)
        if ($Id)      { $A += @("--id", $Id) }
        if ($Password) { $A += @("--password", $Password) }
    } elseif ($Client -eq 'rs') {
        $A = @("-s", $Server)
        if ($Id)       { $A += "--id=$Id" }
        if ($Password) { $A += "--password=$Password" }
        if ($Shell)    { $A += @("--shell", $Shell) }
    } else {
        $A = @("-s", $Server)
        if ($Id)       { $A += @("-i", $Id) }
        if ($Password) { $A += @("-p", $Password) }
        if ($Shell)    { $A += @("-S", $Shell) }
        if ($SshPort)  { $A += @("--ssh-port", $SshPort) }
    }
    if (-not $Gui -and $env:RDEV_GUI -ne '1') { $A += "--no-gui" }

    if ($WinPTYDir) { $env:RDEV_WINPTY_DIR = $WinPTYDir }

    Write-Host ""
    Write-Host "  Starting $ClientName..." -ForegroundColor Cyan
    Write-Host "  $RunPath $($A -join ' ')" -ForegroundColor Gray
    Write-Host ""

    if ($Elevate) {
        try {
            # Start-Process joins ArgumentList without escaping. Quote each
            # Windows argv element, doubling backslashes before quotes/end.
            $CommandLine = ($A | ForEach-Object { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' }) -join ' '
            Start-Process -FilePath $RunPath -ArgumentList $CommandLine -Verb RunAs -Wait | Out-Null
            return
        } catch {
            Write-Warning "Elevation failed; continuing in normal user mode: $($_.Exception.Message)"
        }
    }

    & $RunPath @A
    } finally {
        Remove-Item -Recurse -Force $WorkDir -EA SilentlyContinue
    }
}

# ── Banner: show usage hint when piped via iex ──────────────
Write-Host ""
Write-Host "  RDev client ready!" -ForegroundColor Green
Write-Host "  Usage: " -NoNewline; Write-Host "RDev <server-url> [options]" -ForegroundColor Cyan
Write-Host "  Example: " -NoNewline; Write-Host "RDev wss://rdev.example.com -Password your-password" -ForegroundColor Gray
Write-Host ""
