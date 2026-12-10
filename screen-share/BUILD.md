# Build Mumble Screen Share

Run these commands from the root of the integrated Mumble checkout. The branch uses Mumble 1.5.939 at `dfbac8d3d9c967003e74b4ffc5610f7d45e8f666`. The client includes Mumble and Qt translations. The server includes the WebRTC relay.

## Release workflow

On the fork, run **Actions → Release Mumble Screen Share**. The workflow file must be present on the fork's default branch to appear in Actions. Choose a patch, minor, or major increment. The workflow prepares one source commit with the new release version and Windows file revision, then builds the Windows packages and Debian 12 Docker kit from that commit.

Every run verifies the artifacts. Enable publishing to push the `screen-share-v<version>` tag and publish a prerelease with the portable Windows client, Docker server, and both SHA-256 files. Rerunning the publish job reuses the same commit and already uploaded assets whose hashes match. Review [production validation](PRODUCTION.md) before promoting a prerelease.

Local packages go to `out/release-<version>/packages`. The versioned directory also holds build outputs. Setup EXEs and their checksums go in `packages/local`.

## Windows x64

### Prepare the build inputs

Use Visual Studio 2022 with the x64 MSVC C++ tools, a Windows 10 or 11 SDK, CMake 3.24 or newer, Git, and Python 3.11 or newer. Keep the upstream Mumble submodules at the revisions recorded in the branch.

```powershell
git submodule update --init --recursive
```

The client needs the verified SDK directory containing `verification.json`, the clean pinned Mumble plugin SDK checkout, nlohmann JSON, and the Microsoft WebView2 SDK. Reuse an existing verified directory or run the branch's `screen-share\scripts\Prepare-Dependencies.ps1` to prepare `screen-share\.deps`.

Use the official Mumble Qt 5 dependency archive `mumble_env.x64-windows-static-md.2025-07-29.9578b83ca8.7z`. Verify its SHA-256 before extraction. The extracted directory containing `scripts\buildsystems\vcpkg.cmake` and `installed\x64-windows-static-md` is the toolchain root. [Mumble dependency release](https://github.com/mumble-voip/vcpkg/releases/tag/2025-07_qt5)

```powershell
$archive = Get-Item .\mumble_env.x64-windows-static-md.2025-07-29.9578b83ca8.7z
$expected = 'a046acd18789b6a6b74d8acfe4333cf3e1120b7c1eda9afa2ced41266413d7cc'
if ((Get-FileHash $archive.FullName -Algorithm SHA256).Hash -ne $expected) {
    throw 'The dependency archive hash does not match the published build input.'
}
$dependencies = New-Item -ItemType Directory -Force ..\mumble-dependencies
tar.exe -xf $archive.FullName -C $dependencies.FullName
if ($LASTEXITCODE) { throw 'Dependency extraction failed.' }
$toolchain = Join-Path $dependencies.FullName "$($archive.BaseName)\scripts\buildsystems\vcpkg.cmake"
```

For the relay, use a clean checkout of libdatachannel v0.24.9 including its pinned submodules. Its commit is `bdd115e4f8f303591cb8d1932efed4375036a112`. [Official libdatachannel source](https://github.com/paullouisageneau/libdatachannel/tree/v0.24.9)

```powershell
git clone --branch v0.24.9 --recurse-submodules https://github.com/paullouisageneau/libdatachannel.git ..\libdatachannel
```

### Build and package

The build command uses the inputs above offline. For an existing verified SDK, pass its directory to `-DepsRoot`.

```powershell
.\screen-share\scripts\Build-Windows.ps1 -DepsRoot .\screen-share\.deps -VcpkgToolchain $toolchain -MediaSource ..\libdatachannel -Package
```

For a compile-only run, omit `-Package`. Select verified tools with `-CMake`, `-Python`, `-VisualStudioInstance`, and `-WindowsSdkRoot`. Set `-ReleaseRoot` to use an existing versioned staging directory. Regular builds go in `windows-build`, and the Windows patch build goes in `patch-build`.

### Validate the Windows packages

Run the harness on a disposable Windows desktop with a writable build output directory. Validation uses the WebView2 Runtime and Git for Windows' OpenSSL at its default Program Files path. Build the capture fixture with the same verified SDK inputs.

```powershell
cmake -S .\screen-share -B .\out\screen-share-fixtures -A x64 -DBUILD_TESTING=ON
cmake --build .\out\screen-share-fixtures --config Release --target capture_window
```

Pass locally built client and Windows server ZIPs with their adjacent SHA-256 files. Set the stock client path to an official Mumble 1.5.939 x64 executable with both original audio DLLs beside it. The stock files can come from an installation or an administrative extraction of the official client MSI. The harness verifies the three stock hashes and the package manifests, then stages the verified binaries under `out/screen-share-validation`.

```powershell
$version = (Get-Content .\screen-share\preview\version.json -Raw | ConvertFrom-Json).version
$packages = ".\out\release-$version\packages"
$stockClient = 'C:\QA\Mumble-stock-1.5.939\mumble.exe'
python -B .\screen-share\tests\mumble_native_smoke.py validate `
  --client-package (Join-Path $packages "Mumble-Screen-Share-Client-$version-windows-x64.zip") `
  --server-package (Join-Path $packages "Mumble-Screen-Share-Server-$version-windows-x64.zip") `
  --stock-client $stockClient `
  --capture-fixture .\out\screen-share-fixtures\Release\capture_window.exe
```

For a manual two-client session, use `desktop` with the same ZIP arguments. Open the reported `Launch Both.cmd` inside the test environment. Run `.\screen-share\tests\Verify-DesktopPicker.ps1 -BuildRoot .\out\screen-share-validation` there to check the native picker. Follow the [release checks](PRODUCTION.md) for cross-network playback using the Docker kit.

### Build the in-place Windows client setup

This setup targets the original Mumble 1.5.939 x64 installed in `Program Files\Mumble\client` on Windows 10 version 1607 or newer. It verifies all three stock binaries, saves them in `archived\` next to the client, and applies an embedded Windows Installer patch. To return to stock, open the same setup EXE and select **Remove Screen Share**. Windows Installer restores the stock files and setup verifies them. A later installation reuses the first verified archive.

The 0.9.13 Setup recognizes the verified 0.9.12 patch and its exact installed hashes. It restores the original installation through Windows Installer before applying the new patch. Remove other older patches with the Setup that installed them first.

```powershell
$visualStudioCmake = 'C:\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$officialClientMsi = 'C:\BuildInputs\mumble_client-1.5.939-x64.msi'
.\screen-share\scripts\Build-Windows.ps1 -DepsRoot .\screen-share\.deps -VcpkgToolchain $toolchain -MediaSource ..\libdatachannel `
  -CMake $visualStudioCmake -ClientPatch -Package -StockMsi $officialClientMsi
```

Pass the original signed **client MSI** from the official Windows x64 bundle and the CMake executable bundled with Visual Studio. The patch build retains the stock overlay and Logitech LCD support and uses the separate Windows file revision from `installer/revision.json`. The packager verifies the stock MSI signature and hash, the three patched files, and the final Setup EXE's embedded MSP. If Windows Installer allows application to an administrative image, it also compares the full staged installation.

Before a public release, validate the double-click setup, archive, normal launch, and update removal on a disposable installed copy. Sign the release and provide the Windows client license notices that accompany the ZIP distribution.

## Linux Docker server

On Debian 12 amd64, install the native build and test dependencies from the distribution repositories. Initialize the Mumble submodules and use a clean, pinned libdatachannel checkout.

```bash
sudo apt install build-essential cmake pkg-config git python3 python3-protobuf qtbase5-dev \
    libboost-dev libssl-dev libprotobuf-dev libprotoc-dev protobuf-compiler \
    libcap-dev libqt5sql5-sqlite openssl
python3 -B screen-share/scripts/Release.py linux --media-source ../libdatachannel
```

The command runs relay tests, builds the server, verifies startup, TLS login, and relay signaling, and packages the flat Docker ZIP with its checksum. The native tarball stays in the versioned build directory. Extract the Docker ZIP once and follow the [Docker setup guide](docker/README.md).
