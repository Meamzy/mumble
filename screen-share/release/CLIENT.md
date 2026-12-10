# Mumble Screen Share client for Windows x64

1. Verify the ZIP against its accompanying SHA-256 file, then extract the entire folder.
2. Run `mumble.exe`. Keep `renamenoise.dll` and `speexdsp.dll` beside the executable.
3. Join the patched Mumble server and the same channel as the other participants.
4. Click **Share Screen** and choose a source in the Windows picker. To watch, right-click the user marked **Live** and choose **Watch Screen Share**.

The client uses the Edge WebView2 Runtime and the x64 Microsoft Visual C++ Redistributable. [Microsoft Edge WebView2](https://developer.microsoft.com/en-us/microsoft-edge/webview2/) · [Visual C++ runtime](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170)

Application audio is selected by default. Choose a window and enable its application audio in the picker. The client blocks a system-audio fallback in this mode. Select **System audio** in Mumble when you want the desktop mix, including Mumble voice and other apps. Set resolution and frame rate independently in the share pane. The relay prioritizes frame rate and can lower resolution when bandwidth is limited. Select Russian in Mumble’s interface settings and restart to apply it.

`version.json` records the version, upstream revisions and SHA-256 of each binary. This build is unsigned.
