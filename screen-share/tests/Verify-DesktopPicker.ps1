param([string]$BuildRoot)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$splitPackages = [bool]$BuildRoot
if (-not $splitPackages) {
    $BuildRoot = Join-Path (Split-Path -Parent $PSScriptRoot) 'build'
}
$release = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../preview/version.json') -Raw | ConvertFrom-Json
$directory = (Resolve-Path -LiteralPath (Get-Content -LiteralPath (Join-Path $buildRoot 'desktop-session.txt') -Raw)).Path
$desktop = (Resolve-Path -LiteralPath (Join-Path $buildRoot 'sessions/desktop')).Path
if ((Split-Path -Parent $directory) -ne $desktop -or
    (Split-Path -Leaf $directory) -notmatch ('^' + [regex]::Escape($release.version) + '(-|$)')) {
    throw 'Expected a desktop session for this release.'
}
$package = if ($splitPackages) { Join-Path $directory 'client' }
    else { Join-Path $BuildRoot "$($release.name) $($release.version)" }
$binary = Join-Path $package 'mumble.exe'
$manifest = Get-Content -LiteralPath (Join-Path $package 'version.json') -Raw | ConvertFrom-Json
if ($manifest.version -ne $release.version -or
    ($splitPackages -and ($manifest.component -ne 'client' -or $manifest.platform -ne 'windows-x64')) -or
    (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash -ne $manifest.files.'mumble.exe') {
    throw 'The demo executable or manifest does not match the client package.'
}
$address = [uri](Get-Content -LiteralPath (Join-Path $directory 'connection.txt') -Raw)
if ($address.Scheme -ne 'mumble' -or $address.Host -ne '127.0.0.1' -or $address.Port -lt 1024) {
    throw 'The picker check requires a loopback demo server.'
}

$results = (New-Item -ItemType Directory -Force -Path (Join-Path $buildRoot "sessions/validation/$($release.version)")).FullName
$runId = [guid]::NewGuid().ToString('N')
$run = (New-Item -ItemType Directory -Path (Join-Path $results ('desktop-picker-' + $runId))).FullName

Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,WindowsBase
if (-not ('MumblePickerDesktop' -as [type])) {
    Add-Type @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class MumblePickerDesktop {
    delegate bool EachWindow(IntPtr hwnd, IntPtr param);
    [StructLayout(LayoutKind.Sequential)] struct Point { public int x, y; }
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int left, top, right, bottom; }
    [StructLayout(LayoutKind.Sequential)] struct Monitor { public int size; public Rect display, work; public uint flags; }
    [StructLayout(LayoutKind.Sequential)] struct Mouse { public int x, y; public uint data, flags, time; public UIntPtr extra; }
    [StructLayout(LayoutKind.Sequential)] struct Input { public uint type; public Mouse mouse; }
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr hwnd, uint flag);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr hwnd, EachWindow callback, IntPtr param);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool IsChild(IntPtr parent, IntPtr child);
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll")] static extern uint SendInput(uint count, Input[] events, int size);
    [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool GetMonitorInfo(IntPtr monitor, ref Monitor info);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr hwnd, int action);
    [DllImport("user32.dll")] static extern bool IsZoomed(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool IsIconic(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);

    public static bool PaneVisible(IntPtr owner) {
        bool visible = false;
        EnumChildWindows(owner, (hwnd, param) => {
            var name = new StringBuilder(128);
            GetClassName(hwnd, name, name.Capacity);
            visible = IsWindowVisible(hwnd) && name.ToString() == "MumbleScreensharePluginV1";
            return !visible;
        }, IntPtr.Zero);
        return visible;
    }
    public static void PlaceClients(IntPtr sharer, IntPtr viewer, bool compactSharer) {
        var monitor = new Monitor(); monitor.size = Marshal.SizeOf(typeof(Monitor));
        if (!GetMonitorInfo(MonitorFromWindow(sharer, 2), ref monitor)) throw new InvalidOperationException("Missing desktop work area.");
        int w = monitor.work.right - monitor.work.left, h = monitor.work.bottom - monitor.work.top;
        int offset = Math.Min(160, h / 5);
        int width = Math.Min(w, 735);
        int sharerHeight = Math.Min(h, compactSharer ? 435 : 638), viewerHeight = Math.Min(h - offset, 435);
        foreach (var hwnd in new[] { sharer, viewer }) {
            if (IsIconic(hwnd) || IsZoomed(hwnd)) ShowWindow(hwnd, 9);
        }
        // Expose the sharer's toolbar even while the viewer is the foreground window.
        int overlapOffset = Math.Min(w - width, width / 3);
        if (!SetWindowPos(sharer, IntPtr.Zero, monitor.work.left, monitor.work.top, width, sharerHeight, 0x14) ||
            !SetWindowPos(viewer, IntPtr.Zero, monitor.work.left + overlapOffset, monitor.work.top + offset, width, viewerHeight, 0x14))
            throw new InvalidOperationException("Unable to position QA clients.");
    }
    public static bool BelongsTo(IntPtr hwnd, IntPtr owner, int browser) {
        if (hwnd == IntPtr.Zero) return false;
        uint pid; GetWindowThreadProcessId(hwnd, out pid);
        return GetAncestor(hwnd, 2) == owner || GetAncestor(hwnd, 3) == owner || (browser > 0 && pid == (uint)browser);
    }
    public static bool HitsOwner(int x, int y, IntPtr owner, int browser) {
        return BelongsTo(WindowFromPoint(new Point { x = x, y = y }), owner, browser);
    }
    public static IntPtr[] BrowserChildren(IntPtr owner) {
        var matches = new List<IntPtr>();
        EnumChildWindows(owner, (hwnd, param) => {
            var name = new StringBuilder(128);
            GetClassName(hwnd, name, name.Capacity);
            if (IsWindowVisible(hwnd) && name.ToString().StartsWith("Chrome_", StringComparison.Ordinal)) matches.Add(hwnd);
            return true;
        }, IntPtr.Zero);
        return matches.ToArray();
    }
    public static bool HitsRegion(int x, int y, IntPtr region, IntPtr owner, int browser) {
        var hit = WindowFromPoint(new Point { x = x, y = y });
        return region != IntPtr.Zero && region != owner && BelongsTo(region, owner, browser) &&
            BelongsTo(hit, owner, browser) && (hit == region || IsChild(region, hit));
    }
    public static void Click(int x, int y, IntPtr owner, int browser, IntPtr allowedForeground) {
        var foreground = GetForegroundWindow();
        if (!(BelongsTo(foreground, owner, browser) || (allowedForeground != IntPtr.Zero && foreground == allowedForeground)) ||
            !HitsOwner(x, y, owner, browser)) throw new InvalidOperationException("Another window has the target point or focus. No input sent.");
        foreach (var key in new[] { 1, 2, 4, 16, 17, 18, 91, 92 })
            if (GetAsyncKeyState(key) < 0) throw new InvalidOperationException("Mouse button or modifier is held. No input sent.");
        int left = GetSystemMetrics(76), top = GetSystemMetrics(77), width = GetSystemMetrics(78), height = GetSystemMetrics(79);
        if (x < left || x >= left + width || y < top || y >= top + height) throw new InvalidOperationException("Target outside desktop.");
        var move = new Mouse { x = (int)((x - left + 0.5) * 65536 / width), y = (int)((y - top + 0.5) * 65536 / height), flags = 0xC001 };
        var events = new[] { new Input { mouse = move }, new Input { mouse = new Mouse { flags = 2 } }, new Input { mouse = new Mouse { flags = 4 } } };
        if (SendInput(3, events, Marshal.SizeOf(typeof(Input))) != 3) throw new InvalidOperationException("Desktop rejected the verified click.");
    }
}
'@
}

$root = [System.Windows.Automation.AutomationElement]::RootElement
$children = [System.Windows.Automation.TreeScope]::Children
$descendants = [System.Windows.Automation.TreeScope]::Descendants
$automation = [System.Windows.Automation.AutomationElement]
$walker = [System.Windows.Automation.TreeWalker]::RawViewWalker
function WithName([string]$name) {
    [System.Windows.Automation.PropertyCondition]::new($automation::NameProperty, $name, [System.Windows.Automation.PropertyConditionFlags]::IgnoreCase)
}
function ForProcess([int]$id) {
    [System.Windows.Automation.PropertyCondition]::new($automation::ProcessIdProperty, $id)
}
function Read-Trace($qa) {
    if (Test-Path -LiteralPath $qa.Log) { return [string](Get-Content -LiteralPath $qa.Log -Raw) }
    return ''
}
function Start-Client([string]$role) {
    $source = Join-Path $directory $role
    $profile = (New-Item -ItemType Directory -Path (Join-Path $run $role)).FullName
    $database = Join-Path $profile 'mumble.sqlite'
    Copy-Item -LiteralPath (Join-Path $source 'mumble.sqlite') -Destination $database
    $config = Get-Content -LiteralPath (Join-Path $source 'mumble.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $config.misc.database_location = $database.Replace('\', '/')
    $name = 'Picker' + $role + $runId.Substring(0, 6)
    # A registered demo certificate could otherwise reconnect as the real demo user.
    $rsa = [Security.Cryptography.RSACng]::new(2048)
    try {
        $request = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
            ('CN=' + $name), $rsa, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
        $cert = $request.CreateSelfSigned([DateTimeOffset]::UtcNow.AddMinutes(-5), [DateTimeOffset]::UtcNow.AddDays(1))
        try { $config.certificate = [Convert]::ToBase64String($cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::Pfx, '')) }
        finally { $cert.Dispose() }
    } finally { $rsa.Dispose() }
    $configPath = Join-Path $profile 'mumble.json'
    [IO.File]::WriteAllText($configPath, ($config | ConvertTo-Json -Depth 30), [Text.UTF8Encoding]::new($false))
    $log = Join-Path $profile 'picker.log'
    $start = [Diagnostics.ProcessStartInfo]::new($binary)
    $start.UseShellExecute = $false
    $start.WorkingDirectory = $profile
    $start.Arguments = '--multiple --config "{0}" --default-certificate-dir "{1}" --locale en_US --window-title-ext "Screen Share QA {2}" "mumble://{3}@127.0.0.1:{4}/"' -f $configPath,$profile,$role,$name,$address.Port
    $start.EnvironmentVariables['WEBVIEW2_USER_DATA_FOLDER'] = Join-Path $profile 'WebView2'
    $start.EnvironmentVariables['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] = '--allow-loopback-in-peer-connection'
    $start.EnvironmentVariables.Remove('MUMBLE_SCREENSHARE_DEVTOOLS')
    $start.EnvironmentVariables['MUMBLE_SCREENSHARE_TRACE_FILE'] = $log
    [pscustomobject]@{ Role = $role; Log = $log; Process = [Diagnostics.Process]::Start($start); Owner = [IntPtr]::Zero; Button = $null }
}
function Wait-Toolbar($qa) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $condition = ForProcess $qa.Process.Id
    while ($timer.Elapsed.TotalSeconds -lt 30) {
        if ($qa.Process.HasExited) { throw "QA $($qa.Role) exited before connecting." }
        if ((Read-Trace $qa) -match 'Active Mumble connection') {
            foreach ($window in $root.FindAll($children, $condition)) {
                $owner = [IntPtr]$window.Current.NativeWindowHandle
                if (!$owner -or ![MumblePickerDesktop]::IsWindowEnabled($owner)) { continue }
                foreach ($button in $window.FindAll($descendants, (WithName 'Share Screen'))) {
                    if ($button.Current.IsOffscreen -or !$button.Current.IsEnabled) { continue }
                    $parent = $walker.GetParent($button)
                    while ($null -ne $parent) {
                        if ($parent.Current.ControlType -eq [System.Windows.Automation.ControlType]::ToolBar) {
                            $qa.Owner = $owner
                            $qa.Button = $button
                            return
                        }
                        $parent = $walker.GetParent($parent)
                    }
                }
            }
        }
        Start-Sleep -Milliseconds 200
    }
    throw "No enabled Share Screen toolbar in the connected QA $($qa.Role)."
}

function Test-PhysicalHit($expected, [Windows.Point]$point, [IntPtr]$owner, [int]$browser) {
    if (![MumblePickerDesktop]::HitsOwner([int]$point.X, [int]$point.Y, $owner, $browser)) { return $false }
    $hit = $automation::FromPoint($point)
    for ($i = 0; $null -ne $hit -and $i -lt 40; $i++) {
        if ([System.Windows.Automation.Automation]::Compare($expected, $hit)) { return $true }
        # A Win32 hit may return the same Chromium button through a different UIA provider.
        if ($expected.Current.ControlType -eq [System.Windows.Automation.ControlType]::Button -and
            $hit.Current.ControlType -eq $expected.Current.ControlType -and $expected.Current.Name -eq $hit.Current.Name -and
            $hit.Current.BoundingRectangle.Contains($point) -and $expected.Current.BoundingRectangle.Contains($point)) { return $true }
        $hit = $walker.GetParent($hit)
    }
    return $false
}
function Point-In($rect, [double]$horizontal, [double]$vertical) {
    return [Windows.Point]::new([Math]::Floor($rect.Left + $rect.Width * $horizontal), [Math]::Floor($rect.Top + $rect.Height * $vertical))
}
function Click-Control($control, [IntPtr]$owner, [int]$browser, [IntPtr]$allowedForeground) {
    $rect = $control.Current.BoundingRectangle
    if ($control.Current.IsOffscreen -or !$control.Current.IsEnabled -or $rect.Width -lt 12 -or $rect.Height -lt 12) {
        throw 'QA control has no usable on-screen click target.'
    }
    $point = Point-In $rect 0.5 0.5
    if (!(Test-PhysicalHit $control $point $owner $browser)) { throw 'The target control is covered. No input sent.' }
    [MumblePickerDesktop]::Click([int]$point.X, [int]$point.Y, $owner, $browser, $allowedForeground)
}
function Picker-Region($node, [IntPtr]$owner) {
    for ($i = 0; $null -ne $node -and $i -lt 16; $i++) {
        $handle = [IntPtr]$node.Current.NativeWindowHandle
        if ($handle -ne [IntPtr]::Zero) {
            if ($handle -ne $owner) { return $handle }
            break
        }
        $node = $walker.GetParent($node)
    }
    return [IntPtr]::Zero
}
function Find-VisiblePicker($sharer, $viewer, [int]$browser, $counts) {
    $foreground = [MumblePickerDesktop]::GetForegroundWindow()
    $owned = [MumblePickerDesktop]::BelongsTo($foreground, $sharer.Owner, $browser)
    if ($owned) { $counts.foregroundSharer++ }
    elseif ($foreground -eq $viewer.Owner) { $counts.foregroundViewer++ }
    else { $counts.foregroundOther++ }
    $handles = [Collections.Generic.HashSet[IntPtr]]::new()
    [void]$handles.Add($sharer.Owner)
    if ($owned) { [void]$handles.Add($foreground) }
    foreach ($hwnd in [MumblePickerDesktop]::BrowserChildren($sharer.Owner)) {
        if ($handles.Add($hwnd)) { $counts.browserChildren++ }
    }
    foreach ($processId in @($sharer.Process.Id, $browser)) {
        if ($processId -le 0) { continue }
        foreach ($window in $root.FindAll($children, (ForProcess $processId))) {
            $hwnd = [IntPtr]$window.Current.NativeWindowHandle
            if ($hwnd -ne [IntPtr]::Zero) { [void]$handles.Add($hwnd) }
        }
    }
    # Qt, Chromium Views and the embedded HWNDs can expose separate accessibility trees.
    foreach ($hwnd in $handles) {
        try {
            $window = $automation::FromHandle($hwnd)
            if ($null -eq $window -or [System.Windows.Automation.Automation]::Compare($root, $window)) { continue }
            $counts.roots++
            foreach ($cancel in $window.FindAll($descendants, (WithName 'Cancel'))) {
                $counts.cancel++
                $button = $cancel.Current.BoundingRectangle
                if (!$cancel.Current.IsEnabled -or $cancel.Current.IsOffscreen -or $button.Width -lt 28 -or $button.Height -lt 16) { continue }
                $counts.usableCancel++
                $point = Point-In $button .5 .5
                if (![MumblePickerDesktop]::HitsOwner([int]$point.X, [int]$point.Y, $sharer.Owner, $browser)) { continue }
                $counts.cancelNativeHit++
                $buttonHit = Test-PhysicalHit $cancel $point $sharer.Owner $browser
                if ($buttonHit) { $counts.cancelUIAHit++ }
                $parent = $walker.GetParent($cancel)
                for ($depth = 0; $null -ne $parent -and $depth -lt 20; $depth++) {
                    if ($parent.Current.NativeWindowHandle -eq $sharer.Owner.ToInt64() -or
                        [System.Windows.Automation.Automation]::Compare($root, $parent)) { break }
                    $rect = $parent.Current.BoundingRectangle
                    if (!$parent.Current.IsOffscreen -and $rect.Width -ge 260 -and $rect.Height -ge 150) {
                        $counts.surface++
                        $counts.maxWidth = [Math]::Max($counts.maxWidth, [int]$rect.Width)
                        $counts.maxHeight = [Math]::Max($counts.maxHeight, [int]$rect.Height)
                        $label = $parent.Current.Name -match '(choose|select).*(share|screen|window)|share your screen|wants to share|screen picker'
                        $share = $parent.FindFirst($descendants, (WithName 'Share'))
                        $confirm = $null -ne $share -and !$share.Current.IsOffscreen
                        if ($label) { $counts.pickerLabel++ }
                        if ($confirm) { $counts.share++ }
                        if ($label -or $confirm) {
                            $inside = Point-In $rect .5 .35
                            $interiorOwned = [MumblePickerDesktop]::HitsOwner([int]$inside.X, [int]$inside.Y, $sharer.Owner, $browser)
                            if ($interiorOwned) { $counts.interiorOwned++ }
                            $interiorUIA = $interiorOwned -and (Test-PhysicalHit $parent $inside $sharer.Owner $browser)
                            if ($interiorUIA) { $counts.interiorUIAHit++ }
                            $region = Picker-Region $parent $sharer.Owner
                            $native = [MumblePickerDesktop]::HitsRegion([int]$inside.X, [int]$inside.Y, $region, $sharer.Owner, $browser) -and
                                [MumblePickerDesktop]::HitsRegion([int]$point.X, [int]$point.Y, $region, $sharer.Owner, $browser)
                            if ($native) { $counts.sameNativeRegion++ }
                            if ($owned -and $interiorOwned -and (($buttonHit -and $interiorUIA) -or $native)) {
                                # Never send mouse input to a generic renderer. UIA can invoke the exact Cancel button.
                                $invoke = $null
                                if ($buttonHit -or $cancel.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$invoke)) {
                                    return [pscustomobject]@{ Cancel = $cancel; Bounds = $rect; Point = $inside; Region = $region; Invoke = $invoke }
                                }
                            }
                        }
                    }
                    $parent = $walker.GetParent($parent)
                }
            }
        } catch [System.Windows.Automation.ElementNotAvailableException] {
            $counts.stale++
        }
    }
}
function Assert-PanesClosed($sharer, $viewer) {
    if ([MumblePickerDesktop]::PaneVisible($sharer.Owner) -or [MumblePickerDesktop]::PaneVisible($viewer.Owner)) {
        throw 'A Mumble split pane opened during the picker-only check.'
    }
    if ((Read-Trace $viewer) -match 'Native share toolbar clicked|Native share picker requested') {
        throw 'The viewer received a share action during the sharer test.'
    }
}
function Count-Marker([string]$trace, [string]$marker) {
    return [regex]::Matches($trace, [regex]::Escape($marker)).Count
}

$sharer = $null
$viewer = $null
$oldDpi = [MumblePickerDesktop]::SetThreadDpiAwarenessContext([IntPtr](-4))
try {
    $sharer = Start-Client 'Sharer'
    Wait-Toolbar $sharer
    $viewer = Start-Client 'Viewer'
    Wait-Toolbar $viewer
    foreach ($attempt in 1, 2, 3) {
        $allowedForeground = [IntPtr]::Zero
        if ($attempt -in 1, 3) {
            # Test a foreground sharer first; exercise activation from the background at the smaller size.
            [MumblePickerDesktop]::PlaceClients($sharer.Owner, $viewer.Owner, ($attempt -eq 3))
            $front = if ($attempt -eq 3) { $viewer.Owner } else { $sharer.Owner }
            [void][MumblePickerDesktop]::SetForegroundWindow($front)
            Start-Sleep -Milliseconds 250
            if ([MumblePickerDesktop]::GetForegroundWindow() -ne $front) {
                throw 'The selected QA client could not take foreground. No input sent.'
            }
            if ($attempt -eq 3) { $allowedForeground = $viewer.Owner }
        }
        Assert-PanesClosed $sharer $viewer
        $trace = Read-Trace $sharer
        if ((Count-Marker $trace 'Native share toolbar clicked') -ne ($attempt - 1)) { throw 'Unexpected prior share action.' }
        Click-Control $sharer.Button $sharer.Owner 0 $allowedForeground
        $timer = [Diagnostics.Stopwatch]::StartNew()
        $picker = $null
        $browser = 0
        $refocused = $false
        $counts = [ordered]@{
            attempt = $attempt; foregroundSharer = 0; foregroundViewer = 0; foregroundOther = 0
            roots = 0; browserChildren = 0; cancel = 0; usableCancel = 0; cancelNativeHit = 0; cancelUIAHit = 0
            surface = 0; maxWidth = 0; maxHeight = 0; pickerLabel = 0; share = 0; interiorOwned = 0
            interiorUIAHit = 0; sameNativeRegion = 0; stale = 0; refocused = $false
        }
        while ($timer.Elapsed.TotalSeconds -lt 15) {
            $trace = Read-Trace $sharer
            if ((Count-Marker $trace 'Native share picker settled') -ge $attempt) { throw "Picker $attempt settled before it became usable." }
            $browsers = [regex]::Matches($trace, 'Browser PID (\d+)')
            if ($browsers.Count -gt 0) { $browser = [int]$browsers[$browsers.Count - 1].Groups[1].Value }
            if ((Count-Marker $trace 'Native share picker requested') -eq $attempt -and
                (Count-Marker $trace 'Native share picker dispatch accepted') -eq $attempt) {
                $picker = Find-VisiblePicker $sharer $viewer $browser $counts
                if ($null -ne $picker) { break }
                if ($attempt -eq 3 -and !$refocused -and $timer.Elapsed.TotalSeconds -ge 5 -and
                    [MumblePickerDesktop]::GetForegroundWindow() -eq $viewer.Owner) {
                    $refocused = [MumblePickerDesktop]::SetForegroundWindow($sharer.Owner)
                    $counts.refocused = $refocused
                }
            }
            Start-Sleep -Milliseconds 160
        }
        $summary = $counts | ConvertTo-Json -Compress
        [IO.File]::AppendAllText((Join-Path $run 'picker-observations.jsonl'), $summary + [Environment]::NewLine)
        if ($null -eq $picker) { throw "Attempt $attempt did not find a usable Windows source picker. UIA observations: $summary" }
        if ((Count-Marker $trace 'Native share toolbar clicked') -ne $attempt) { throw 'Expected one toolbar action per physical click.' }
        $hosts = [regex]::Matches($trace, 'Native share picker host (\d+)x(\d+)')
        if ($hosts.Count -ne $attempt -or [int]$hosts[$attempt-1].Groups[1].Value -lt 260 -or
            [int]$hosts[$attempt-1].Groups[2].Value -lt 150) { throw 'The browser picker host is missing or clipped.' }
        Assert-PanesClosed $sharer $viewer
        $bounds = $picker.Bounds
        if ($null -eq $picker.Invoke) {
            Click-Control $picker.Cancel $sharer.Owner $browser ([IntPtr]::Zero)
            $method = 'mouse'
        } else {
            $point = Point-In $picker.Cancel.Current.BoundingRectangle .5 .5
            if (![MumblePickerDesktop]::BelongsTo([MumblePickerDesktop]::GetForegroundWindow(), $sharer.Owner, $browser) -or
                ![MumblePickerDesktop]::HitsRegion([int]$point.X, [int]$point.Y, $picker.Region, $sharer.Owner, $browser) -or
                ![MumblePickerDesktop]::HitsRegion([int]$picker.Point.X, [int]$picker.Point.Y, $picker.Region, $sharer.Owner, $browser)) {
                throw 'The native picker lost foreground or was covered before Cancel.'
            }
            $picker.Invoke.Invoke()
            $method = 'accessible Cancel'
        }
        Write-Output ("Attempt {0}: foreground picker {1:N0} x {2:N0} physical pixels; Cancel via {3}." -f $attempt,$bounds.Width,$bounds.Height,$method)
        $timer.Restart()
        do {
            Start-Sleep -Milliseconds 120
            $trace = Read-Trace $sharer
        } while ($timer.Elapsed.TotalSeconds -lt 7 -and (Count-Marker $trace 'Native share picker settled closed') -lt $attempt)
        if ((Count-Marker $trace 'Native share picker settled closed') -ne $attempt -or
            (Count-Marker $trace 'Native share picker settled') -ne $attempt) { throw "Cancel for picker $attempt did not settle cleanly." }
        $timer.Restart()
        do {
            $toolbarPoint = Point-In $sharer.Button.Current.BoundingRectangle .5 .5
            $backInMumble = [MumblePickerDesktop]::GetForegroundWindow() -eq $sharer.Owner -and
                (Test-PhysicalHit $sharer.Button $toolbarPoint $sharer.Owner 0)
            if ($backInMumble) { break }
            Start-Sleep -Milliseconds 100
        } while ($timer.Elapsed.TotalSeconds -lt 3)
        if (!$backInMumble) { throw 'Cancel did not restore the unobstructed native Mumble toolbar.' }
        Assert-PanesClosed $sharer $viewer
        if ($refocused) { throw 'The compact background click required explicitly focusing the sharer before the picker became visible.' }
    }
    Write-Output 'First click, immediate retry, and compact-window background activation passed. All three native pickers were cancelled.'
} finally {
    if ($oldDpi -ne [IntPtr]::Zero) { [void][MumblePickerDesktop]::SetThreadDpiAwarenessContext($oldDpi) }
    foreach ($qa in @($viewer, $sharer)) {
        if ($null -ne $qa -and !$qa.Process.HasExited) {
            [void]$qa.Process.CloseMainWindow()
            if (!$qa.Process.WaitForExit(3500)) { Stop-Process -InputObject $qa.Process }
        }
    }
    Write-Output "QA profiles and native traces: $run"
}
