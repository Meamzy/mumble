# Build Mumble Screen Share

Run these commands from the root of the integrated Mumble checkout. The branch uses Mumble 1.5.939 at `dfbac8d3d9c967003e74b4ffc5610f7d45e8f666`. The client includes Mumble and Qt translations. The server includes the WebRTC relay.

## Windows x64

### Prepare the build inputs

Use Visual Studio 2022 with the x64 MSVC C++ tools, a Windows 10 or 11 SDK, CMake 3.24 or newer, Git, and Python 3. Keep the upstream Mumble submodules at the revisions recorded in the branch.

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

### Compile

The build command uses the inputs above offline. For an existing verified SDK, pass its directory to `-DepsRoot`.

```powershell
.\screen-share\scripts\Build-Windows.ps1 -DepsRoot .\screen-share\.deps -VcpkgToolchain $toolchain -MediaSource ..\libdatachannel
```

The default output root is `out\screen-share-x64`. The client files `mumble.exe`, `renamenoise.dll`, and `speexdsp.dll` are in `client\Release`. The server executable is in `server\Release\mumble-server.exe`. To select an existing tool installation or another build directory, pass `-CMake`, `-Python`, `-VisualStudioInstance`, `-WindowsSdkRoot`, or `-BuildRoot`.

### Package

The packaging command writes separate client and server ZIPs with SHA-256 files. Use `--output-dir` to stage candidate packages outside the published `releases` directory. Use either pair of component inputs to package one component independently.

```powershell
$packages = '.\out\screen-share-x64\packages'
python .\screen-share\scripts\Package-Windows.py --client-dir .\out\screen-share-x64\client\Release --server-dir .\out\screen-share-x64\server\Release --deps-root .\screen-share\.deps --media-source ..\libdatachannel --output-dir $packages
```

### Validate the Windows packages

Run the harness under the Codex Windows command sandbox with a desktop session and a writable build output directory. Validation uses the WebView2 Runtime and Git for Windows' OpenSSL at its default Program Files path. Build the capture fixture with the same verified SDK inputs.

```powershell
cmake -S .\screen-share -B .\out\screen-share-fixtures -A x64 -DBUILD_TESTING=ON
cmake --build .\out\screen-share-fixtures --config Release --target capture_window
```

Pass locally built client and Windows server ZIPs with their adjacent SHA-256 files. Set the stock client path to an official Mumble 1.5.939 x64 executable with both original audio DLLs beside it. The stock files can come from an installation or an administrative extraction of the official client MSI. The harness verifies the three stock hashes and the package manifests, then stages the verified binaries under `out/screen-share-validation`.

```powershell
$version = (Get-Content .\screen-share\preview\version.json -Raw | ConvertFrom-Json).version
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

Compile with `-ClientPatch` to retain stock overlay and Logitech LCD support. The patch reuses the installed helpers and plugins. Keep `windowsPatchFileRevision` in `screen-share/installer/revision.json` increasing independently of the release version.

```powershell
.\screen-share\scripts\Build-Windows.ps1 -DepsRoot .\screen-share\.deps -VcpkgToolchain $toolchain -MediaSource ..\libdatachannel -ClientPatch
python -B .\screen-share\scripts\Package-Windows-Patch.py `
  --stock-msi $officialClientMsi `
  --client-build .\out\windows-client-patch-build\client\Release `
  --sdk-bin $versionedWindowsSdkBin `
  --cmake $visualStudioCmake `
  --out .\out\windows-client-patch\packages
```

Pass the original signed **client MSI** from the official Windows x64 bundle. `$versionedWindowsSdkBin` is the folder under the SDK's `bin` directory that contains `x86\MsiMsp.exe`. `$visualStudioCmake` is the signed CMake executable bundled with Visual Studio Build Tools. The packager checks the stock MSI signature and SHA-256, verifies the embedded files against the build, and stages an administrative-image application. It writes one setup EXE to `--out` and prints its SHA-256. A restricted build shell can verify the patch contents while Windows Installer requires elevation for the staged application.

Before a public release, validate the double-click setup, archive, normal launch, and update removal on a disposable installed copy. Sign the release and provide the Windows client license notices that accompany the ZIP distribution.

## Linux server

The native CMake target uses the Linux Qt5 and OpenSSL libraries. The shell script builds the server only with the pinned libdatachannel checkout from the build steps above. Use CMake 3.21 or newer for bundled libSRTP.

On Debian 12 or Ubuntu 24.04 amd64, install the build dependencies, SQLite driver, and smoke-test tools from the distribution repositories.

```bash
sudo apt install build-essential cmake pkg-config git python3 python3-protobuf qtbase5-dev \
    libboost-dev libssl-dev libprotobuf-dev libprotoc-dev protobuf-compiler \
    libcap-dev libqt5sql5-sqlite openssl
bash screen-share/scripts/Build-Linux-Server.sh ../libdatachannel
/usr/bin/python3 screen-share/scripts/Package-Linux-Server.py \
    --server out/server-linux/mumble-server --media-source ../libdatachannel
```

Initialize the Mumble submodules and use a clean, pinned libdatachannel checkout as described above. The packager verifies that the local Ubuntu binary starts, completes a Mumble login over TLS, and responds through the screen-share relay handler. It writes the distribution-labelled candidate and its SHA-256 file under `releases`.

For a GitHub build, put the workflow file on your fork's default branch. Run **Build Linux screen-share server** under Actions and download its Ubuntu 24.04 amd64 artifact.

Use the [server setup guide](release/SERVER.md) and complete the [release checks](PRODUCTION.md) with the resulting package before wider distribution.

## Docker server kit

First build and package the Debian 12 amd64 server as described above. Then, from the Mumble checkout, run:

    python3 screen-share/scripts/Package-Docker.py releases/Mumble-Screen-Share-Server-0.9.10-debian-12-amd64.tar.gz

The command verifies the server package and writes a Docker build ZIP and checksum in releases. Users extract the ZIP once and follow the [Docker setup guide](docker/README.md).

For a packaging-only update, pass `--reuse-native-version` with the version of the verified Debian archive. The packager checks that the native source, dependencies, and CMake configuration match and records the original binary's version and source commit.
