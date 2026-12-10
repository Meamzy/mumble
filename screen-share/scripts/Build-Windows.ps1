[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $DepsRoot,
    [Parameter(Mandatory)] [string] $VcpkgToolchain,
    [Parameter(Mandatory)] [string] $MediaSource,
    [string] $SourceRoot,
    [string] $BuildRoot,
    [string] $ReleaseRoot,
    [string] $CMake = 'cmake',
    [string] $Python = 'python',
    [string] $VisualStudioInstance,
    [string] $WindowsSdkRoot,
    [switch] $ConfigureOnly,
    [switch] $ClientPatch,
    [switch] $Package,
    [string] $StockMsi,
    [ValidateRange(1, 128)] [int] $Parallel = [Math]::Min(6, [Environment]::ProcessorCount)
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($env:OS -ne 'Windows_NT') { throw 'Run this build on Windows x64.' }

if (!$SourceRoot) { $SourceRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot) }
$source = (Resolve-Path -LiteralPath $SourceRoot).Path
$feature = Join-Path $source 'screen-share'
foreach ($file in @('screen-share\CMakeLists.txt', 'src\murmur\ScreenShareRelay.h')) {
    if (!(Test-Path -LiteralPath (Join-Path $source $file) -PathType Leaf)) {
        throw "The integrated Mumble source tree is missing $file in $source."
    }
}
$release = Get-Content -LiteralPath (Join-Path $feature 'preview\version.json') -Raw | ConvertFrom-Json
if ($release.version -notmatch '^\d+\.\d+\.\d+$' -or $release.upstreamVersion -notmatch '^\d+\.\d+\.\d+$') {
    throw 'Invalid screen share release metadata.'
}
if ($Package -and $ConfigureOnly) { throw 'Packaging requires a compiled build.' }
if ($Package -and $ClientPatch) {
    if (!$StockMsi) { throw 'Pass -StockMsi with the official Mumble client MSI to build setup.' }
    $StockMsi = (Resolve-Path -LiteralPath $StockMsi).Path
}
if (!$ReleaseRoot) { $ReleaseRoot = Join-Path $source "out\release-$($release.version)" }
$ReleaseRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ReleaseRoot)
if (!$BuildRoot) {
    $buildDirectory = if ($ClientPatch) { 'patch-build' } else { 'windows-build' }
    $BuildRoot = Join-Path $ReleaseRoot $buildDirectory
}
$build = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildRoot)
$deps = (Resolve-Path -LiteralPath $DepsRoot).Path
$toolchain = (Resolve-Path -LiteralPath $VcpkgToolchain).Path
$media = (Resolve-Path -LiteralPath $MediaSource).Path
$cmakeExe = (Get-Command $CMake -CommandType Application -ErrorAction Stop).Source
$pythonExe = (Get-Command $Python -CommandType Application -ErrorAction Stop).Source
if (!(Test-Path -LiteralPath (Join-Path $deps 'verification.json') -PathType Leaf)) {
    throw "Missing verification.json in $deps. Prepare the verified SDK directory first."
}
# The containing Qt/vcpkg archive must also have been verified before extraction.
$toolchainHash = '7d88e14c65338d72ab949ee36ea3415366289688c15b94a2ebff606eb2992974'
if ((Get-FileHash -LiteralPath $toolchain -Algorithm SHA256).Hash -ne $toolchainHash) {
    throw 'The vcpkg toolchain does not match the pinned Mumble Qt 5 archive.'
}
$gitOptions = @('-c', "safe.directory=$($media.Replace('\','/'))", '-C', $media)
$mediaHead = & git @gitOptions rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $mediaHead -ne 'bdd115e4f8f303591cb8d1932efed4375036a112') {
    throw 'Expected the official libdatachannel v0.24.9 commit.'
}
& git @gitOptions diff --quiet --ignore-submodules=none HEAD --
if ($LASTEXITCODE -ne 0) { throw 'Expected a clean libdatachannel source tree and submodules.' }
$submodules = & git @gitOptions submodule status --recursive
if ($LASTEXITCODE -ne 0 -or ($submodules -match '^[-+U]')) {
    throw 'Initialize the pinned libdatachannel submodules before building.'
}

if (!$WindowsSdkRoot) { $WindowsSdkRoot = $env:WindowsSdkDir }
if (!$WindowsSdkRoot) { $WindowsSdkRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10' }
$odbc = Get-ChildItem -LiteralPath (Join-Path $WindowsSdkRoot 'Lib') -Directory |
    Where-Object { $_.Name -match '^\d+(\.\d+){1,3}$' } |
    Sort-Object -Property { [version]$_.Name } -Descending |
    ForEach-Object { Join-Path $_.FullName 'um\x64\odbc32.lib' } |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
    Select-Object -First 1
if (!$odbc) { throw 'Expected um\x64\odbc32.lib under the Windows SDK Lib directory.' }

$clientPatchOptions = @()
if ($ClientPatch) {
    $sdkVersion = (Get-Item -LiteralPath $odbc).Directory.Parent.Parent.Name
    $fxc = Join-Path $WindowsSdkRoot "bin\$sdkVersion\x64\fxc.exe"
    $signature = Get-AuthenticodeSignature -LiteralPath $fxc
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch '^CN=Microsoft Corporation(,|$)') {
        throw 'Expected the signed Microsoft FXC tool in the selected Windows SDK.'
    }
    $version = Get-Content -LiteralPath (Join-Path $feature 'installer\revision.json') -Raw | ConvertFrom-Json
    $revision = $version.windowsPatchFileRevision
    $clientPatchOptions = @('-Dupdate=ON', '-Doverlay=ON', '-Doverlay-xcompile=OFF', '-Dg15=ON', '-Dg15-helper=OFF',
        "-DFXC:FILEPATH=$fxc", "-DMUMBLE_WINDOWS_FILE_REVISION=$revision")
}

$common = @(
    '-S', $source, '-G', 'Visual Studio 17 2022', '-A', 'x64',
    "-DBUILD_NUMBER=$($release.upstreamVersion.Split('.')[-1])", '-DCMAKE_BUILD_TYPE=Release', '-Dstatic=ON', '-Dtests=OFF', '-Dpackaging=OFF',
    '-Dupdate=OFF', '-Doverlay=OFF', '-Dg15=OFF', '-Dg15-helper=ON', '-DMUMBLE_WINDOWS_FILE_REVISION=', '-Dice=OFF', '-Dplugins=OFF',
    '-Dwarnings-as-errors=OFF', '-Dlto=OFF', '-DVCPKG_MANIFEST_INSTALL=OFF',
    '-DVCPKG_TARGET_TRIPLET=x64-windows-static-md', "-DCMAKE_TOOLCHAIN_FILE=$toolchain",
    "-DPYTHON_INTERPRETER:FILEPATH=$pythonExe", "-DLIB_ODBC32:FILEPATH=$odbc",
    "-DSCREEN_SHARE_PROJECT=$feature", "-DSCREEN_SHARE_MEDIA_SOURCE=$media", "-DDEPS:PATH=$deps",
    "-DCMAKE_VS_GLOBALS=UseMultiToolTask=true;EnforceProcessCountAcrossBuilds=true;CL_MPCount=$Parallel"
)
if ($VisualStudioInstance) {
    $instance = (Resolve-Path -LiteralPath $VisualStudioInstance).Path
    $common += "-DCMAKE_GENERATOR_INSTANCE=$instance"
}
$components = if ($ClientPatch) { @('client') } else { @('client', 'server') }
foreach ($component in $components) {
    $directory = Join-Path $build $component
    if ($component -eq 'client') {
        $target = 'mumble'
        $options = @('-Dclient=ON', '-Dserver=OFF', '-Dtranslations=ON') + $clientPatchOptions
    } else {
        $target = 'mumble-server'
        $options = @('-Dclient=OFF', '-Dserver=ON')
    }
    # Windows PowerShell can turn redirected native warnings into error records.
    # Let CMake's exit status decide whether the build succeeded.
    try {
        $ErrorActionPreference = 'Continue'
        & $cmakeExe @common -B $directory @options
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for $component." }
        if ($ConfigureOnly) { continue }
        & $cmakeExe --build $directory --config Release --target $target --parallel $Parallel
        if ($LASTEXITCODE -ne 0) { throw "CMake build failed for $target." }
    } finally { $ErrorActionPreference = 'Stop' }
    Write-Output (Get-Item -LiteralPath (Join-Path $directory "Release\$target.exe")).FullName
}

if ($Package) {
    $scripts = Join-Path $feature 'scripts'
    $packages = Join-Path $ReleaseRoot 'packages'
    $clientBuild = Join-Path $build 'client\Release'
    if ($ClientPatch) {
        $sdkBin = Join-Path $WindowsSdkRoot "bin\$sdkVersion"
        $options = @('--stock-msi', $StockMsi, '--client-build', $clientBuild,
            '--sdk-bin', $sdkBin, '--cmake', $cmakeExe, '--out', (Join-Path $packages 'local'))
        if ($VisualStudioInstance) { $options += @('--vs-instance', $instance) }
        & $pythonExe -B (Join-Path $scripts 'Package-Windows-Patch.py') @options
    } else {
        & $pythonExe -B (Join-Path $scripts 'Package-Windows.py') --client-dir $clientBuild `
            --server-dir (Join-Path $build 'server\Release') --deps-root $deps --media-source $media --output-dir $packages
    }
    if ($LASTEXITCODE -ne 0) { throw 'Windows packaging failed.' }
}
