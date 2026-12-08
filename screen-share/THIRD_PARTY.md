# Build dependencies

The dependency preparation script obtains the following SDKs from their official sources. Their licences apply to their respective components:

- [Mumble plugin SDK 1.5.939](https://github.com/mumble-voip/mumble/tree/v1.5.939/plugins): [BSD 3-Clause](https://github.com/mumble-voip/mumble/blob/v1.5.939/LICENSE).
- [nlohmann/json 3.11.3](https://github.com/nlohmann/json/tree/v3.11.3): [MIT](https://github.com/nlohmann/json/blob/v3.11.3/LICENSE.MIT).
- [Microsoft WebView2 SDK 1.0.3296.44](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.3296.44): Microsoft licence terms in the NuGet package. The installed Evergreen WebView2 Runtime is a separate Microsoft component.

Preparation checks Mumble's exact Git commit, the JSON header's published SHA-256, Microsoft's Authenticode signature on NuGet, and NuGet package signatures on WebView2. CMake rechecks recorded file hashes. The preparation script can also download the Microsoft-signed C++ Build Tools bootstrapper without executing it. No remote JavaScript or web application is loaded into the plugin window.

The local build uses Microsoft C++ Build Tools installed with explicit approval through `Install-BuildTools.ps1`, which verifies the bootstrapper's hash and Microsoft Authenticode signature before execution. NuGet's trusted author is pinned to Microsoft's published signing certificate in `scripts/nuget.config`. The local WebView2 package verification completed with zero errors and eight revocation-server-unreachable warnings, retained in `.deps/downloads/webview2-verification.log`; those warnings limit the revocation assurance of this check.

CMake embeds this notice and the dependency licence files into the single DLL as RCDATA resources 201–204. Dependency provenance remains recorded in `.deps/verification.json` in the build workspace. The UI palette uses color values from Mumble's bundled Dark/Lite themes; the layout and SVG controls are authored here. These provenance checks reduce risk and do not certify an absence of vulnerabilities or malware.
