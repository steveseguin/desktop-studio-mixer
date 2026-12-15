# Sign a staged Windows artifact. Never fall back to the development certificate.
param(
    [Parameter(Mandatory)][string]$Path,
    [Parameter(Mandatory)][string]$MetadataFile,
    [string]$DlibPath
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw 'Expected a staged artifact file.' }
if (!(Test-Path -LiteralPath $MetadataFile -PathType Leaf)) { throw 'Expected an Artifact Signing metadata file.' }
$file = (Get-Item -LiteralPath $Path).FullName
$metadata = (Get-Item -LiteralPath $MetadataFile).FullName
$config = Get-Content -Raw -LiteralPath $metadata | ConvertFrom-Json
foreach ($field in 'Endpoint', 'CodeSigningAccountName', 'CertificateProfileName') {
    if ([string]::IsNullOrWhiteSpace($config.$field)) { throw "Missing Artifact Signing field $field." }
}
$client = Join-Path $env:LOCALAPPDATA 'Programs\Microsoft.ArtifactSigning.Client'
if (!$DlibPath) { $DlibPath = Join-Path $client '1.0.151\bin\x64\Azure.CodeSigning.Dlib.dll' }
$library = Get-AuthenticodeSignature -LiteralPath $DlibPath
if ($library.Status -ne 'Valid' -or $library.SignerCertificate.GetNameInfo('SimpleName', $false) -ne 'Microsoft Corporation') {
    throw 'Expected a verified Microsoft Artifact Signing client.'
}
$sdk = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
$tool = Get-ChildItem -LiteralPath $sdk -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' -and (Test-Path -LiteralPath "$($_.FullName)\x64\signtool.exe") } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$tool) { throw 'Install Windows SDK x64 SignTool.' }
$signtool = Join-Path $tool.FullName 'x64\signtool.exe'
$oldPath = $env:Path
$oldRoot = $env:DOTNET_ROOT
$oldRoot64 = $env:DOTNET_ROOT_X64
try {
    # Support per-user installations without changing system settings.
    $cli = Join-Path $env:LOCALAPPDATA 'Programs\AzureCLI\bin'
    if ((Test-Path -LiteralPath "$cli\az.cmd") -and !(Get-Command az -ErrorAction SilentlyContinue)) {
        $env:Path = "$cli;$env:Path"
    }
    if (Test-Path -LiteralPath "$client\dotnet\dotnet.exe") {
        $env:DOTNET_ROOT = "$client\dotnet"
        $env:DOTNET_ROOT_X64 = $env:DOTNET_ROOT
    }
    & $signtool sign /fd SHA256 /tr 'http://timestamp.acs.microsoft.com' /td SHA256 /dlib $library.Path /dmdf $metadata $file
    if ($LASTEXITCODE -ne 0) { throw "Artifact Signing failed for $file." }
    & $signtool verify /pa /all /tw $file
    if ($LASTEXITCODE -ne 0) { throw "Authenticode verification failed for $file." }
    $signature = Get-AuthenticodeSignature -LiteralPath $file
    if ($signature.Status -ne 'Valid' -or !$signature.TimeStamperCertificate) {
        throw "A trusted, timestamped signature is required for $file."
    }
} finally {
    $env:Path = $oldPath
    $env:DOTNET_ROOT = $oldRoot
    $env:DOTNET_ROOT_X64 = $oldRoot64
}
