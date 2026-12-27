# TopoDia Release Build & Packaging Pipeline (Windows PowerShell 5.1 compatible)
[CmdletBinding()]
param(
    [ValidateSet("Free", "Support", "Both")]
    [string]$Edition = "Both",

    [string]$Version = "",

    [string]$OutputDir = "",

    [string]$QtBin = "D:\CODE\Qt\6.11.2\mingw_64\bin",

    [string]$MinGwBin = "D:\CODE\Qt\Tools\mingw1310_64\bin",

    [string]$MsysBin = "D:\CODE\C\msys\mingw64\bin",

    [string]$CMakeBin = "D:\CODE\Qt\Tools\CMake_64\bin",

    [string]$NinjaBin = "D:\CODE\Qt\Tools\Ninja",

    [string]$IsccPath = "C:\Users\a2022\AppData\Local\Programs\Inno Setup 6\ISCC.exe",

    [switch]$SkipBuild,

    [switch]$SkipInstaller,

    [switch]$SkipSmoke
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent $scriptDir

if ([string]::IsNullOrWhiteSpace($Version)) {
    $versionMdPath = Join-Path $repoRoot "version\version.md"
    if (-not (Test-Path $versionMdPath)) {
        throw "Cannot determine version: missing $versionMdPath and -Version was not specified."
    }
    $firstLine = Get-Content -Path $versionMdPath -Encoding UTF8 -TotalCount 1
    if ($firstLine -match '^##[ ]+([^ \r\n]+)') {
        $Version = $Matches[1]
    } else {
        throw "Failed to parse version from first line of $versionMdPath`: '$firstLine'"
    }
}

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $repoRoot "build-release\output"
}

$qtPrefix = Split-Path -Parent $QtBin
$cmakeExe = Join-Path $CMakeBin "cmake.exe"
$windeployqtExe = Join-Path $QtBin "windeployqt.exe"
$objdumpExe = Join-Path $MinGwBin "objdump.exe"
$issPath = Join-Path $repoRoot "packaging\TopoDia-Setup.iss"
$licensesSrcDir = Join-Path $repoRoot "packaging\licenses"

if ($Edition -eq "Both") {
    $editions = @("Free", "Support")
} else {
    $editions = @($Edition)
}

Write-Host "=== TopoDia Release Pipeline ==="
Write-Host "Version  : $Version"
Write-Host "Editions : $($editions -join ', ')"
Write-Host "RepoRoot : $repoRoot"
Write-Host "OutputDir: $OutputDir"

if (-not (Test-Path $windeployqtExe)) { throw "Missing windeployqt.exe: $windeployqtExe" }
if (-not (Test-Path $objdumpExe)) { throw "Missing objdump.exe: $objdumpExe" }
if (-not (Test-Path $licensesSrcDir)) { throw "Missing licenses directory: $licensesSrcDir" }
if (-not $SkipBuild -and -not (Test-Path $cmakeExe)) { throw "Missing cmake.exe: $cmakeExe" }
if (-not $SkipInstaller) {
    if (-not (Test-Path $IsccPath)) { throw "Missing ISCC.exe: $IsccPath" }
    if (-not (Test-Path $issPath)) { throw "Missing Inno Setup script: $issPath" }
}

$requiredRuntimeDlls = @(
    @{ Dir = $MinGwBin; Name = "libgcc_s_seh-1.dll" },
    @{ Dir = $MinGwBin; Name = "libstdc++-6.dll" },
    @{ Dir = $MinGwBin; Name = "libwinpthread-1.dll" },
    @{ Dir = $MsysBin;  Name = "libzstd.dll" }
)

$requiredStageFiles = @(
    "Qt6Core.dll",
    "Qt6Gui.dll",
    "Qt6Widgets.dll",
    "Qt6Network.dll",
    "libzstd.dll",
    "libgcc_s_seh-1.dll",
    "libstdc++-6.dll",
    "libwinpthread-1.dll",
    "platforms\qwindows.dll"
)

$requiredLicenseFiles = @(
    "LICENSE.GPLv3.txt",
    "LICENSE.LGPLv3.txt",
    "LICENSE.GCC-Runtime-Exception.txt",
    "LICENSE.MinGW-w64-runtime.txt",
    "LICENSE.winpthreads-COPYING.txt",
    "LICENSE.Zstd-BSD-3-Clause.txt",
    "THIRD_PARTY_NOTICES.txt"
)

$requiredImports = @(
    "Qt6Core.dll",
    "Qt6Gui.dll",
    "Qt6Widgets.dll",
    "Qt6Network.dll"
)

$forbiddenImportPatterns = @(
    "Qt6Charts",
    "Qt6Graphs",
    "Qt6WebEngine"
)

function Invoke-CheckedCommand {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [string]$StepName
    )
    Write-Host "  -> $StepName"
    & $FilePath @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$StepName failed with exit code $LASTEXITCODE."
    }
}

$originalPath = $env:Path
try {
    $env:Path = "$QtBin;$MinGwBin;$CMakeBin;$NinjaBin;$originalPath"

    foreach ($ed in $editions) {
        $lower = $ed.ToLowerInvariant()
        $supportFlag = if ($ed -eq "Support") { "ON" } else { "OFF" }
        $buildDir = Join-Path $repoRoot "build-release\cmake-$lower"
        $stageDir = Join-Path $repoRoot "build-release\stage-$lower"
        $builtExe = Join-Path $buildDir "TopoDia.exe"

        Write-Host ""
        Write-Host "========================================"
        Write-Host "Processing edition: $ed (Support=$supportFlag)"
        Write-Host "========================================"

        # 1. Configure & Build
        if (-not $SkipBuild) {
            $cmakeArgs = @(
                "-S", $repoRoot,
                "-B", $buildDir,
                "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_PREFIX_PATH=$qtPrefix",
                "-DTOPODIA_ENABLE_SUPPORT=$supportFlag",
                "-DTOPODIA_APP_VERSION=$Version"
            )
            Invoke-CheckedCommand -FilePath $cmakeExe -Arguments $cmakeArgs -StepName "CMake configure ($ed)"
            Invoke-CheckedCommand -FilePath $cmakeExe -Arguments @("--build", $buildDir, "--target", "TopoDia", "-j", "8") -StepName "CMake build TopoDia ($ed)"
        } else {
            Write-Host "  -> Skipping build (-SkipBuild)."
        }

        if (-not (Test-Path $builtExe)) {
            throw "Built executable not found: $builtExe"
        }

        # 2. Rebuild clean stage directory
        Write-Host "  -> Preparing clean stage directory: $stageDir"
        if (Test-Path $stageDir) {
            Remove-Item -Path $stageDir -Recurse -Force
        }
        New-Item -ItemType Directory -Path $stageDir -Force | Out-Null

        $stageExe = Join-Path $stageDir "TopoDia.exe"
        Copy-Item -Path $builtExe -Destination $stageExe -Force

        # 3. Deploy Qt runtime via windeployqt
        $deployArgs = @(
            "--release",
            "--no-compiler-runtime",
            "--dir", $stageDir,
            $stageExe
        )
        Invoke-CheckedCommand -FilePath $windeployqtExe -Arguments $deployArgs -StepName "windeployqt ($ed)"

        # 4. Copy MinGW runtime & Zstd DLLs
        Write-Host "  -> Copying MinGW runtime and libzstd.dll"
        foreach ($dll in $requiredRuntimeDlls) {
            $src = Join-Path $dll.Dir $dll.Name
            if (-not (Test-Path $src)) {
                throw "Missing runtime DLL: $src"
            }
            Copy-Item -Path $src -Destination (Join-Path $stageDir $dll.Name) -Force
        }

        # 5. Copy license files
        $stageLicensesDir = Join-Path $stageDir "licenses"
        Write-Host "  -> Copying license files to $stageLicensesDir"
        New-Item -ItemType Directory -Path $stageLicensesDir -Force | Out-Null
        Copy-Item -Path (Join-Path $licensesSrcDir "*") -Destination $stageLicensesDir -Recurse -Force

        # 6. Compliance & dependency audit gate
        Write-Host "  -> Running compliance and dependency audit ($ed)"
        foreach ($rel in $requiredStageFiles) {
            $full = Join-Path $stageDir $rel
            if (-not (Test-Path $full)) {
                throw "Audit failed ($ed): missing required runtime file $rel"
            }
        }
        foreach ($lic in $requiredLicenseFiles) {
            $full = Join-Path $stageLicensesDir $lic
            if (-not (Test-Path $full)) {
                throw "Audit failed ($ed): missing required license file licenses\$lic"
            }
        }

        $objdumpOutput = & $objdumpExe -p $stageExe
        if ($LASTEXITCODE -ne 0) {
            throw "objdump failed for $stageExe with exit code $LASTEXITCODE."
        }
        $importedDlls = @()
        foreach ($line in $objdumpOutput) {
            if ($line -match '^\s*DLL Name:\s*(\S+)') {
                $importedDlls += $Matches[1]
            }
        }
        Write-Host "     Imported DLLs: $($importedDlls -join ', ')"

        foreach ($reqImp in $requiredImports) {
            $found = $false
            foreach ($imp in $importedDlls) {
                if ($imp -ieq $reqImp) {
                    $found = $true
                    break
                }
            }
            if (-not $found) {
                throw "Audit failed ($ed): missing required import $reqImp in TopoDia.exe"
            }
        }

        foreach ($imp in $importedDlls) {
            foreach ($pat in $forbiddenImportPatterns) {
                if ($imp -like "*$pat*") {
                    throw "Audit failed ($ed): forbidden Qt dependency detected in import table: $imp"
                }
            }
        }

        if ($ed -eq "Free") {
            $forbiddenFreeItems = Get-ChildItem -Path $stageDir -Recurse -File | Where-Object {
                ($_.Name -ieq "TopoDiaFree.exe") -or
                (($_.Name -like "*support*") -and ($_.Extension -ieq ".dll" -or $_.Extension -ieq ".pdb"))
            }
            if ($forbiddenFreeItems) {
                $badNames = ($forbiddenFreeItems | ForEach-Object { $_.FullName }) -join "; "
                throw "Audit failed (Free): forbidden Support/TopoDiaFree artifacts found in stage: $badNames"
            }
        }

        # 7. Isolated launch smoke test without Qt in PATH
        if (-not $SkipSmoke) {
            Write-Host "  -> Running isolated launch smoke test ($ed, no Qt in PATH)"
            $smokeTmp = Join-Path $repoRoot ("build-release\smoke-tmp-$lower-" + [guid]::NewGuid().ToString("N"))
            $smokeAppData = Join-Path $smokeTmp "AppData\Roaming"
            $smokeLocalAppData = Join-Path $smokeTmp "AppData\Local"
            $smokeTemp = Join-Path $smokeTmp "Temp"
            New-Item -ItemType Directory -Path $smokeAppData, $smokeLocalAppData, $smokeTemp -Force | Out-Null

            $proc = $null
            try {
                $psi = New-Object System.Diagnostics.ProcessStartInfo
                $psi.FileName = $stageExe
                $psi.WorkingDirectory = $stageDir
                $psi.UseShellExecute = $false
                $psi.CreateNoWindow = $true
                $psi.EnvironmentVariables["PATH"] = "C:\Windows\System32;C:\Windows"
                $psi.EnvironmentVariables["QT_QPA_PLATFORM"] = "offscreen"
                $psi.EnvironmentVariables["APPDATA"] = $smokeAppData
                $psi.EnvironmentVariables["LOCALAPPDATA"] = $smokeLocalAppData
                $psi.EnvironmentVariables["TEMP"] = $smokeTemp
                $psi.EnvironmentVariables["TMP"] = $smokeTemp
                $psi.EnvironmentVariables["USERPROFILE"] = $smokeTmp
                $psi.EnvironmentVariables["HOME"] = $smokeTmp
                $psi.EnvironmentVariables["XDG_CONFIG_HOME"] = $smokeAppData

                $proc = [System.Diagnostics.Process]::Start($psi)
                Start-Sleep -Seconds 2
                $proc.Refresh()
                if ($proc.HasExited) {
                    $codeHex = "0x{0:X8}" -f ($proc.ExitCode -band 0xFFFFFFFFL)
                    throw "Isolated smoke test failed ($ed): TopoDia.exe exited prematurely with code $($proc.ExitCode) ($codeHex)."
                }
                Write-Host "     Smoke test passed: process stayed alive (PID $($proc.Id))."
            } finally {
                if ($proc -ne $null -and -not $proc.HasExited) {
                    try { $null = $proc.CloseMainWindow() } catch {}
                    Start-Sleep -Milliseconds 500
                    $proc.Refresh()
                    if (-not $proc.HasExited) {
                        try { $proc.Kill() } catch {}
                        $null = $proc.WaitForExit(3000)
                    }
                }
                if ($proc -ne $null) { $proc.Dispose() }
                if (Test-Path $smokeTmp) {
                    Remove-Item -Path $smokeTmp -Recurse -Force -ErrorAction SilentlyContinue
                }
            }
        } else {
            Write-Host "  -> Skipping isolated smoke test (-SkipSmoke)."
        }

        # 8. Build Inno Setup installer
        if (-not $SkipInstaller) {
            if (-not (Test-Path $OutputDir)) {
                New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
            }
            $isccArgs = @(
                "/DEdition=$ed",
                "/DAppVersion=$Version",
                "/DRepoRoot=$repoRoot",
                "/DStageDir=$stageDir",
                "/DOutputDir=$OutputDir",
                $issPath
            )
            Invoke-CheckedCommand -FilePath $IsccPath -Arguments $isccArgs -StepName "Inno Setup ($ed)"

            $installerPath = Join-Path $OutputDir "TopoDia-$Version-$ed-Setup.exe"
            if (-not (Test-Path $installerPath)) {
                throw "Expected installer was not produced: $installerPath"
            }
            $fi = Get-Item -Path $installerPath
            $hash = (Get-FileHash -Path $installerPath -Algorithm SHA256).Hash
            $sizeMB = [Math]::Round($fi.Length / 1MB, 2)
            Write-Host "  -> Produced: $installerPath"
            Write-Host "     Size    : $($fi.Length) bytes ($sizeMB MB)"
            Write-Host "     SHA-256 : $hash"
        } else {
            Write-Host "  -> Skipping installer generation (-SkipInstaller)."
        }
    }
} finally {
    $env:Path = $originalPath
}

Write-Host ""
Write-Host "=== TopoDia Release Pipeline Completed Successfully ==="
