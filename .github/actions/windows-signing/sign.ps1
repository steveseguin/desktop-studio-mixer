# Single-file entry point for PowerShell, NSIS, Inno Setup and electron-builder.
param([Parameter(Mandatory, Position=0)][string]$Path, [switch]$NsisUninstaller)
$ErrorActionPreference = 'Stop'
if ($NsisUninstaller -or [IO.Path]::GetFileName($Path) -eq 'uninst.e32.tmp') {
    # NSIS and Inno Setup stage the uninstaller under a temporary name.
    # SignTool needs the PE file extension. Only copy back a verified EXE.
    $exe = Join-Path $env:RUNNER_TEMP ("uninstaller-" + [guid]::NewGuid() + ".exe")
    Copy-Item -LiteralPath $Path -Destination $exe
    try {
        & $PSCommandPath -Path $exe
        Copy-Item -LiteralPath $exe -Destination $Path -Force
    } finally {
        Remove-Item -LiteralPath $exe -Force
    }
    return
}
if ($env:GITHUB_ACTIONS -ne 'true' -or [IO.Path]::GetExtension($Path) -notin '.exe','.dll','.vst3','.node') {
    throw 'Expected a Windows binary on the signing runner.'
}
$client = Join-Path $env:RUNNER_TEMP 'signing-client'
$sign = Join-Path $PSScriptRoot '../../../native-qt/qa/sign-azure-artifact.ps1'
# This client selects Azure CLI via metadata.json. Its bundled Azure.Identity
# rejects individual credential names in AZURE_TOKEN_CREDENTIALS.
& $sign -Path $Path -MetadataFile "$client/metadata.json" -DlibPath "$client/bin/x64/Azure.CodeSigning.Dlib.dll"
$signature = Get-AuthenticodeSignature -LiteralPath $Path
if ($signature.Status -ne 'Valid' -or !$signature.TimeStamperCertificate -or
    $signature.SignerCertificate.GetNameInfo('SimpleName', $false) -cne 'Steve Seguin') {
    throw "Unexpected publisher or missing trusted timestamp for $Path"
}
Write-Host "Verified publisher and timestamp for $(Split-Path -Leaf $Path)"
