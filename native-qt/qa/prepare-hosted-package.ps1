# Runs in a fresh GitHub-hosted workspace. Never execute the downloaded build.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:GITHUB_REF -ne 'refs/heads/main') {
    throw 'Expected a GitHub Actions run on main.'
}
function Get-StudioDependency([string]$Url, [string]$Path, [string]$Hash) {
    & curl.exe --silent --show-error --location --fail --retry 3 --output $Path $Url
    if ($LASTEXITCODE -or (Get-FileHash -LiteralPath $Path).Hash -ne $Hash) {
        throw "Download or SHA-256 check failed for $Path"
    }
}
$nsis = Join-Path $env:RUNNER_TEMP 'nsis-3.11-setup.exe'
Get-StudioDependency 'https://downloads.sourceforge.net/project/nsis/NSIS%203/3.11/nsis-3.11-setup.exe' $nsis '38d49f8fe09b1c332b01d0940e57b7258f4447733643273a01c59959ad9d3b0a'
$installation = Start-Process -FilePath $nsis -ArgumentList '/S' -WindowStyle Hidden -PassThru -Wait
if ($installation.ExitCode -or !(Test-Path "${env:ProgramFiles(x86)}\NSIS\makensis.exe")) { throw 'NSIS installation failed' }

# Qt 6.10.0, VC runtime, codecs, chat and FFmpeg come from the qualified release.
# Extract only the runtime and notices. The application always comes from this run.
$archive = Join-Path $env:RUNNER_TEMP 'studio-runtime.zip'
Get-StudioDependency 'https://github.com/steveseguin/desktop-studio-mixer/releases/download/v0.10.1/desktop-studio-0.10.1-windows-x64.zip' $archive '93845109a1a2f347b61cf0aacc21b3dc6392c0f273ac67d96b3faa04df97d9ae'
$dest = 'desktop-studio-portable'
if (Test-Path $dest) { throw 'Expected an empty workspace for package staging.' }
& tar.exe -xf $archive --exclude "$dest/desktop-studio.exe" --exclude "$dest/docs" --exclude "$dest/tools"
if ($LASTEXITCODE -or (Test-Path "$dest/desktop-studio.exe")) { throw 'Unexpected baseline archive.' }
foreach ($path in 'Qt6Core.dll','platforms/qwindows.dll','imageformats/qwebp.dll','ffmpeg/bin/ffmpeg.exe','ssn/manifest.json') {
    if (!(Test-Path -LiteralPath "$dest/$path" -PathType Leaf)) { throw "Missing $path" }
}
Copy-Item -LiteralPath 'compiled/desktop-studio.exe' -Destination $dest
Copy-Item -LiteralPath 'README.md','LICENSE','native-qt/resources/vdoninja.ico' -Destination $dest -Force
New-Item -ItemType Directory -Path "$dest/docs","$dest/tools/mcp" | Out-Null
Copy-Item -Path 'docs/mixer*.md','docs/rtsp*.md','docs/mixer-layout-import.png','docs/game-capture-base.md' -Destination "$dest/docs"
foreach ($name in 'studio-client.mjs','studio-cli.mjs','studio-mcp.mjs','studio.cmd') {
    Copy-Item -LiteralPath "native-qt/tools/mcp/$name" -Destination "$dest/tools/mcp"
}
Copy-Item -LiteralPath 'native-qt/resources/studio-control.json' -Destination "$dest/tools/mcp"
if ((Get-Content native-qt/CMakeLists.txt -Raw) -notmatch 'project\(video-mixer-native-qt VERSION (\d+\.\d+\.\d+) ') {
    throw 'Invalid application version.'
}
"STUDIO_VERSION=$($Matches[1])" >> $env:GITHUB_ENV
