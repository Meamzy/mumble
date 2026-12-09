# Mumble Screen Share

This branch adds an integrated screen-share pane to Mumble for Windows x64, with a WebRTC relay built into the Mumble server. It is based on the official Mumble v1.5.939 commit `dfbac8d3d9c967003e74b4ffc5610f7d45e8f666`. Stock Mumble clients can still join the server for voice.

Click **Share Screen** in the Mumble toolbar and choose a source in the Windows picker. After a user starts sharing, right-click their name in the channel and choose **Watch Screen Share**.

Select Russian in Mumble’s interface language settings and restart the client. The screen-share toolbar, Watch menu item, live indicator, and embedded pane follow the same language.

- [Windows x64 releases](../releases/README.md)
- [Build from source](BUILD.md)

The Windows client uses the Microsoft Edge WebView2 Runtime. The relay defaults to loopback. The release includes the configuration instructions for an administrator to enable a reachable media endpoint for remote testing.
