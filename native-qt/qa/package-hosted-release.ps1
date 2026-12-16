param([Parameter(Mandatory)][ValidateSet('Package','Verify')][string]$Stage)
$ErrorActionPreference = 'Stop'
$version = $env:STUDIO_VERSION
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Missing release version.' }
$pkg = (Get-Item -LiteralPath 'desktop-studio-portable').FullName
$app = Join-Path $pkg 'desktop-studio.exe'
$stem = Join-Path (Get-Location) "release/desktop-studio-$version"
$setup = "$stem-setup.exe"
$zip = "$stem-windows-x64.zip"
function Confirm-StudioPublisher([string]$File) {
    $signature = Get-AuthenticodeSignature -LiteralPath $File
    if ($signature.Status -ne 'Valid' -or !$signature.TimeStamperCertificate -or
        $signature.SignerCertificate.GetNameInfo('SimpleName',$false) -cne 'Steve Seguin') {
        throw "Expected a timestamped Steve Seguin signature trusted by Windows for $File"
    }
    Write-Output "Verified timestamp and publisher for $(Split-Path $File -Leaf)"
}
Confirm-StudioPublisher $app
if ($Stage -eq 'Package') {
    New-Item -ItemType Directory -Path 'release' | Out-Null
    & tar.exe -a -cf $zip desktop-studio-portable
    if ($LASTEXITCODE) { throw 'Portable archive failed.' }
    & "${env:ProgramFiles(x86)}\NSIS\makensis.exe" /V2 "/DVERSION=$version" "/DBUILD_BIN_DIR=$pkg" "/DOUTFILE=$setup" native-qt/installer-mixer.nsi
    if ($LASTEXITCODE) { throw 'Installer packaging failed.' }
    return
}
Confirm-StudioPublisher $setup
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::OpenRead($zip)
try {
    $items = @($archive.Entries | Where-Object FullName -eq 'desktop-studio-portable/desktop-studio.exe')
    if ($items.Count -ne 1) { throw 'Expected one Studio application in the archive.' }
    $stream = $items[0].Open()
    try {
        if ((Get-FileHash -InputStream $stream).Hash -ne (Get-FileHash -LiteralPath $app).Hash) {
            throw 'Archived app does not match the signed executable.'
        }
    } finally { $stream.Dispose() }
} finally { $archive.Dispose() }
$sums = foreach ($file in $setup,$zip) {
    "$((Get-FileHash -LiteralPath $file).Hash.ToLowerInvariant())  $(Split-Path $file -Leaf)"
}
$sums | Set-Content -Encoding ascii release/SHA256SUMS.txt
$sums >> $env:GITHUB_STEP_SUMMARY
