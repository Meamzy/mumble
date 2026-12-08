param([switch]$DownloadBuildTools)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# Download and verify dependencies. Never install a downloaded build-tool installer.
$projectRoot = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$depsRoot = Join-Path $projectRoot '.deps'
$downloadRoot = Join-Path $depsRoot 'downloads'
$sourceRoot = Join-Path $depsRoot 'mumble-source'
$expectedCommit = 'dfbac8d3d9c967003e74b4ffc5610f7d45e8f666'
$jsonHash = '9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6'
$webviewVersion = '1.0.3296.44'
New-Item -ItemType Directory -Force -Path $downloadRoot, (Join-Path $depsRoot 'include\nlohmann'), (Join-Path $depsRoot 'licenses') | Out-Null

function Download-File([string]$Uri, [string]$Destination) {
    if (-not $Uri.StartsWith('https://', [StringComparison]::Ordinal)) { throw 'HTTPS is required.' }
    if (-not (Test-Path -LiteralPath $Destination)) {
        Write-Host "Downloading $Uri"
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -UseBasicParsing -Uri $Uri -OutFile "$Destination.part" -MaximumRedirection 5 -TimeoutSec 180
        Move-Item -LiteralPath "$Destination.part" -Destination $Destination
    }
}
function Assert-MicrosoftSignature([string]$Path) {
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne 'Valid' -or -not $signature.SignerCertificate -or
        $signature.SignerCertificate.Subject -notmatch '(^|,\s*)O=Microsoft Corporation(,|$)') {
        throw "Microsoft signature verification failed for $Path. File will not be executed. Status: $($signature.Status)"
    }
    Write-Host "Verified Microsoft publisher: $([IO.Path]::GetFileName($Path))"
}
function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

if (-not (Test-Path -LiteralPath $sourceRoot)) {
    & git clone --branch v1.5.939 --depth 1 --no-recurse-submodules 'https://github.com/mumble-voip/mumble.git' $sourceRoot
    if ($LASTEXITCODE) { throw 'Official Mumble source download failed.' }
}
$origin = & git -C $sourceRoot remote get-url origin
if ($LASTEXITCODE -or $origin -ne 'https://github.com/mumble-voip/mumble.git') { throw 'Unexpected Mumble source origin.' }
$commit = & git -C $sourceRoot rev-parse HEAD
if ($LASTEXITCODE -or $commit -ne $expectedCommit) { throw "Mumble source must be official v1.5.939 commit $expectedCommit." }
& git -C $sourceRoot diff --quiet HEAD --
if ($LASTEXITCODE) { throw 'The downloaded Mumble source has tracked modifications. Review them before building.' }
Write-Host "Verified Mumble source commit: $commit"

$jsonHeader = Join-Path $depsRoot 'include\nlohmann\json.hpp'
Download-File 'https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp' $jsonHeader
if ((Hash $jsonHeader) -ne $jsonHash) { throw 'JSON header does not match the SHA-256 published by its official maintainer.' }
$jsonLicense = Join-Path $depsRoot 'licenses\nlohmann-json-LICENSE.txt'
Download-File 'https://raw.githubusercontent.com/nlohmann/json/v3.11.3/LICENSE.MIT' $jsonLicense
Copy-Item -LiteralPath (Join-Path $sourceRoot 'LICENSE') -Destination (Join-Path $depsRoot 'licenses\Mumble-LICENSE.txt') -Force

# NuGet must be Microsoft-signed before it is allowed to execute.
$nuget = Join-Path $downloadRoot 'nuget-6.11.1.exe'
Download-File 'https://dist.nuget.org/win-x86-commandline/v6.11.1/nuget.exe' $nuget
Assert-MicrosoftSignature $nuget
$package = Join-Path $downloadRoot "microsoft.web.webview2.$webviewVersion.nupkg"
Download-File "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$webviewVersion/microsoft.web.webview2.$webviewVersion.nupkg" $package
$verificationOutput = & $nuget verify -All $package -ConfigFile (Join-Path $PSScriptRoot 'nuget.config') -NonInteractive -ForceEnglishOutput 2>&1
$verificationResult = $LASTEXITCODE
$verificationOutput | ForEach-Object { Write-Host $_ }
[IO.File]::WriteAllLines((Join-Path $downloadRoot 'webview2-verification.log'), [string[]]$verificationOutput)
if ($verificationResult) { throw 'WebView2 package signature verification failed. Package will not be extracted.' }

# Fresh extraction directory; check paths before writing and record every file.
# No downloaded installer or package installation script is executed.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$sdkName = "webview2-$webviewVersion-$([guid]::NewGuid().ToString('N'))"
$sdkRoot = Join-Path $depsRoot $sdkName
New-Item -ItemType Directory -Path $sdkRoot | Out-Null
$sdkPrefix = [IO.Path]::GetFullPath($sdkRoot) + [IO.Path]::DirectorySeparatorChar
$sdkFiles = @()
$archive = [IO.Compression.ZipFile]::OpenRead($package)
try {
    foreach ($entry in $archive.Entries) {
        $relative = $entry.FullName.Replace('/', [IO.Path]::DirectorySeparatorChar)
        $destination = [IO.Path]::GetFullPath((Join-Path $sdkRoot $relative))
        if (-not $destination.StartsWith($sdkPrefix, [StringComparison]::OrdinalIgnoreCase)) { throw 'Unsafe path in WebView2 archive.' }
        if (-not $entry.Name) { continue }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $destination, $false)
        $sdkFiles += @{ path = $entry.FullName; sha256 = (Hash $destination) }
    }
} finally { $archive.Dispose() }

$receipt = [ordered]@{
    schema = 1
    mumbleRepository = 'https://github.com/mumble-voip/mumble.git'
    mumbleCommit = $expectedCommit
    mumbleHeaderSHA256 = (Hash (Join-Path $sourceRoot 'plugins\MumblePlugin.h'))
    jsonSHA256 = $jsonHash
    webview2Version = $webviewVersion
    webview2PackageSHA256 = (Hash $package)
    webview2SignatureVerified = $true
    webview2Directory = $sdkName
    webview2Files = $sdkFiles
}
if ($DownloadBuildTools) {
    $installer = Join-Path $downloadRoot 'vs_buildtools.exe'
    Download-File 'https://aka.ms/vs/17/release/vs_buildtools.exe' $installer
    Assert-MicrosoftSignature $installer
    $receipt['buildToolsBootstrapperSHA256'] = Hash $installer
    Write-Host "Verified build tools installer downloaded to $installer. It has NOT been executed."
}
$receiptPath = Join-Path $depsRoot 'verification.json'
[IO.File]::WriteAllText($receiptPath, ($receipt | ConvertTo-Json -Depth 8), (New-Object Text.UTF8Encoding($false)))
Write-Host "Verified dependencies prepared. Receipt: $receiptPath"
