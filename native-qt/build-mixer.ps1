param(
    [string]$BuildDirectory = 'build-mixer',
    [string]$PackageDirectory = 'dist/desktop-studio-portable',
    [ValidateRange(1, 64)][int]$Jobs = 8,
    [switch]$Package,
    [switch]$RequireTrustedSignature,
    [ValidateNotNullOrEmpty()][string]$ArtifactSigningMetadata,
    [ValidateNotNullOrEmpty()][string]$ArtifactSigningDlib,
    [switch]$Installer
)
$ErrorActionPreference = 'Stop'
if ($ArtifactSigningDlib -and !$ArtifactSigningMetadata) {
    throw '-ArtifactSigningDlib requires -ArtifactSigningMetadata.'
}
if ($ArtifactSigningMetadata) {
    if (!$Package -and !$Installer) { throw 'Artifact Signing requires -Package or -Installer.' }
    $ArtifactSigningMetadata = (Resolve-Path -LiteralPath $ArtifactSigningMetadata).Path
}
function Invoke-StudioSigning([string]$Path) {
    if ($ArtifactSigningMetadata) {
        & (Join-Path $PSScriptRoot 'qa/sign-azure-artifact.ps1') -Path $Path -MetadataFile $ArtifactSigningMetadata -DlibPath $ArtifactSigningDlib
        return
    }
    & (Join-Path $PSScriptRoot 'qa/sign-artifacts.ps1') -FilePaths @($Path)
    if ($LASTEXITCODE -ne 0) { throw "Signing failed for $Path." }
    if (!$RequireTrustedSignature) { return }
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne 'Valid') {
        throw "Windows did not validate the signature for $Path. $($signature.StatusMessage)"
    }
}
& (Join-Path $PSScriptRoot 'tools/restore-webview2.ps1')
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$vsRoot = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vsRoot) { throw 'Visual Studio C++ build tools are required.' }
$buildRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot $BuildDirectory))
if (!$buildRoot.StartsWith(([IO.Path]::GetFullPath($PSScriptRoot) + [IO.Path]::DirectorySeparatorChar), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The build directory must be inside native-qt.'
}
$configureArgs = @('-S', $PSScriptRoot, '-B', $buildRoot, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DVERSUS_BUILD_TESTS=OFF')
$vcpkgRoot = if ($env:VCPKG_ROOT) { $env:VCPKG_ROOT } else { 'C:/vcpkg' }
if (Test-Path "$vcpkgRoot/scripts/buildsystems/vcpkg.cmake") {
    $configureArgs += "-DCMAKE_TOOLCHAIN_FILE=$vcpkgRoot/scripts/buildsystems/vcpkg.cmake"
    $configureArgs += '-DVCPKG_TARGET_TRIPLET=x64-windows'
}
foreach ($dependency in @('mbedtls', 'libdatachannel', 'spdlog', 'cxxopts', 'opus', 'spout2')) {
    $cachedSource = Join-Path $PSScriptRoot "third_party/cache/$dependency-src"
    if (Test-Path $cachedSource) { $configureArgs += "-DFETCHCONTENT_SOURCE_DIR_$($dependency.ToUpperInvariant())=$cachedSource" }
}
# Import the compiler environment; no file operations cross shells.
$compilerEnv = & cmd /d /s /c "`"$vsRoot/Common7/Tools/VsDevCmd.bat`" -arch=amd64 >nul && set"
foreach ($entry in $compilerEnv) {
    if ($entry -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
& cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw 'Configure failed.' }
& cmake --build $buildRoot --target video-mixer --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }
& (Join-Path $PSScriptRoot 'tools/sync-ssn-pack.ps1') -Destination (Join-Path $buildRoot 'bin/ssn')
if ($Package -or $Installer) {
    # A fresh worktree may compile without the optional FFmpeg bundle, but a
    # release needs it for recording/playback. Fail before signing or archiving.
    if (!(Test-Path -LiteralPath (Join-Path $buildRoot 'bin/ffmpeg/bin/ffmpeg.exe'))) {
        throw 'Release packaging requires FFmpeg. Run native-qt/tools/fetch-ffmpeg-lgpl.ps1 and rebuild.'
    }
    # Stage new releases separately so previous qualified packages stay intact.
    $packageRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot $PackageDirectory))
    $distRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'dist'))
    if (!$packageRoot.StartsWith(($distRoot + [IO.Path]::DirectorySeparatorChar), [StringComparison]::OrdinalIgnoreCase)) {
        throw 'The package directory must be inside native-qt/dist.'
    }
    # A named review is a snapshot. Never merge a previous build's files
    # (for example, legacy MCP dependencies) into the new ZIP or installer.
    # The default release directory keeps its documented stable path.
    $requestedRoot = $packageRoot
    $release = (Split-Path -Leaf $requestedRoot) -eq 'desktop-studio-portable'
    $stageParent = $null
    if (!$release) {
        $number = 1
        while ((Test-Path -LiteralPath $packageRoot) -or
               (Test-Path -LiteralPath "$packageRoot-windows-x64.zip") -or
               (Test-Path -LiteralPath "$packageRoot-setup.exe")) {
            $number++
            $packageRoot = "$requestedRoot-$number"
        }
        if ($number -gt 1) { Write-Output "Preserving existing review artifacts. Packaging in $packageRoot" }
    } elseif (Test-Path -LiteralPath $requestedRoot) {
        # Keep the ZIP's top-level folder name stable. Stage beside the old
        # release so that signing or installer failures leave it runnable.
        $current = Get-Item -LiteralPath $requestedRoot -Force
        if (!$current.PSIsContainer -or ($current.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Expected a regular package directory at $requestedRoot"
        }
        $stageParent = Join-Path $current.Parent.FullName ('.stage-' + [guid]::NewGuid().ToString('N'))
        $packageRoot = Join-Path $stageParent $current.Name
    }
    New-Item -ItemType Directory -Path $packageRoot | Out-Null
    & (Join-Path $PSScriptRoot 'tools/sync-ssn-pack.ps1') -Destination (Join-Path $packageRoot 'ssn')
    # Developer builds may contain test executables and Qt6Test.dll.
    # Copy only application payloads into the user-facing package.
    Get-ChildItem -LiteralPath "$buildRoot/bin" | Where-Object {
        $_.Name -eq 'desktop-studio.exe' -or $_.Name -eq 'ffmpeg' -or
        ($_.Extension -eq '.dll' -and $_.Name -ne 'Qt6Test.dll')
    } | Copy-Item -Destination $packageRoot -Recurse -Force
    $deploy = Join-Path $vcpkgRoot 'installed/x64-windows/tools/Qt6/bin/windeployqt.exe'
    # Ship the app-local CRT below. Asking Qt to deploy it too adds a
    # redundant machine-wide VC installer to the portable archive.
    & $deploy --release --no-translations --no-opengl-sw --no-compiler-runtime "$packageRoot/desktop-studio.exe"
    if ($LASTEXITCODE -ne 0) { throw 'Qt packaging failed.' }
    & (Join-Path $PSScriptRoot 'tools/stage-image-codecs.ps1') -VcpkgRoot $vcpkgRoot -PackageRoot $packageRoot
    # The vcpkg Qt JPEG plugin dynamically links libjpeg-turbo. windeployqt
    # deploys the plugin but does not copy this non-Qt runtime dependency.
    $jpegPlugin = Join-Path $packageRoot 'imageformats/qjpeg.dll'
    if ((Test-Path -LiteralPath $jpegPlugin) -and
        [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($jpegPlugin)).Contains('jpeg62.dll')) {
        Copy-Item -LiteralPath (Join-Path $vcpkgRoot 'installed/x64-windows/bin/jpeg62.dll') -Destination $packageRoot -Force
        $imageNotices = Join-Path $packageRoot 'licenses'
        New-Item -ItemType Directory -Force -Path $imageNotices | Out-Null
        Copy-Item -LiteralPath (Join-Path $vcpkgRoot 'installed/x64-windows/share/libjpeg-turbo/copyright') -Destination (Join-Path $imageNotices 'libjpeg-turbo.txt') -Force
    }
    # App-local VC runtime keeps the portable package and per-user setup usable
    # without an administrator installing the machine-wide redistributable.
    $crt = Join-Path $env:VCToolsRedistDir 'x64/Microsoft.VC143.CRT'
    if (!(Test-Path $crt)) { throw 'Cannot locate the Visual C++ x64 redistributable DLLs.' }
    Copy-Item -Path (Join-Path $crt '*.dll') -Destination $packageRoot -Force
    foreach ($file in 'msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll') {
        if (!(Test-Path -LiteralPath (Join-Path $packageRoot $file))) { throw "Missing app-local runtime: $file" }
    }
    Copy-Item (Join-Path $PSScriptRoot '../LICENSE') $packageRoot
    Copy-Item (Join-Path $PSScriptRoot '../README.md') $packageRoot
    Copy-Item (Join-Path $PSScriptRoot 'resources/vdoninja.ico') $packageRoot
    $automation = Join-Path $packageRoot 'tools/mcp'
    New-Item -ItemType Directory -Force -Path $automation | Out-Null
    # The native stdio server and its schema are embedded in desktop-studio.exe.
    # Keep the dependency-free CLI and legacy MCP launcher for existing clients.
    foreach ($file in @('studio-client.mjs','studio-cli.mjs','studio-mcp.mjs','studio.cmd')) {
        Copy-Item (Join-Path $PSScriptRoot "tools/mcp/$file") $automation -Force
    }
    Copy-Item (Join-Path $PSScriptRoot 'resources/studio-control.json') $automation -Force
    $packageDocs = Join-Path $packageRoot 'docs'
    New-Item -ItemType Directory -Force -Path $packageDocs | Out-Null
    Copy-Item -Path (Join-Path $PSScriptRoot '../docs/mixer*.md') -Destination $packageDocs -Force
    Copy-Item (Join-Path $PSScriptRoot '../docs/mixer-layout-import.png') -Destination $packageDocs -Force
    Copy-Item (Join-Path $PSScriptRoot '../docs/game-capture-base.md') $packageDocs -Force
    Copy-Item -Path (Join-Path $PSScriptRoot '../docs/rtsp*.md') -Destination $packageDocs -Force
    Copy-Item (Join-Path $PSScriptRoot 'third_party/webview2/LICENSE.txt') (Join-Path $packageRoot 'WebView2-LICENSE.txt')
    $notices = Join-Path $packageRoot 'licenses'
    New-Item -ItemType Directory -Force -Path $notices | Out-Null
    Copy-Item (Join-Path $PSScriptRoot 'vendor/PROVENANCE.txt') $notices -Force
    Copy-Item (Join-Path $PSScriptRoot 'vendor/rnnoise/COPYING') (Join-Path $notices 'RNNoise-BSD.txt') -Force
    Copy-Item (Join-Path $PSScriptRoot 'vendor/virtualcam/OBS-COPYING') (Join-Path $notices 'OBS-GPL.txt') -Force
    Copy-Item (Join-Path $PSScriptRoot 'vendor/virtualcam/dshow/COPYING') (Join-Path $notices 'libdshowcapture-LGPL.txt') -Force
    # Sign the payload before archiving so the portable and installed app agree.
    Invoke-StudioSigning "$packageRoot/desktop-studio.exe"
    $project = Get-Content (Join-Path $PSScriptRoot 'CMakeLists.txt') -Raw
    if ($project -notmatch 'project\(video-mixer-native-qt VERSION ([0-9.]+)') { throw 'Cannot read app version.' }
    $appVersion = $matches[1]
    # Named review packages must not overwrite a qualified release of the same version.
    $artifactBase = if ($release) {
        Join-Path (Split-Path -Parent $requestedRoot) "desktop-studio-$appVersion"
    } else {
        $packageRoot
    }
    $zipPath = "$artifactBase-windows-x64.zip"
    & tar.exe -a -c -f $zipPath -C (Split-Path -Parent $packageRoot) (Split-Path -Leaf $packageRoot)
    if ($LASTEXITCODE -ne 0) { throw 'Portable archive failed.' }
    if ($Installer) {
        $nsis = "${env:ProgramFiles(x86)}/NSIS/makensis.exe"
        if (!(Test-Path $nsis)) { throw 'Install NSIS 3 to build the installer.' }
        $setupPath = "$artifactBase-setup.exe"
        & $nsis /V2 "/DVERSION=$appVersion" "/DBUILD_BIN_DIR=$packageRoot" "/DOUTFILE=$setupPath" (Join-Path $PSScriptRoot 'installer-mixer.nsi')
        if ($LASTEXITCODE -ne 0) { throw 'Installer packaging failed.' }
        Invoke-StudioSigning $setupPath
        Write-Output "Installer: $setupPath"
    }
    if ($stageParent) {
        $previous = "$requestedRoot-previous-$(Get-Date -Format 'yyyyMMdd-HHmmssfff')"
        # Directory.Move refuses to merge with another directory.
        [IO.Directory]::Move($requestedRoot, $previous)
        try {
            [IO.Directory]::Move($packageRoot, $requestedRoot)
        } catch {
            [IO.Directory]::Move($previous, $requestedRoot)
            throw
        }
        [IO.Directory]::Delete($stageParent, $false) # empty staging parent only
        $packageRoot = $requestedRoot
        Write-Output "Previous portable folder: $previous"
    }
    Write-Output "Portable app: $packageRoot/desktop-studio.exe"
}
