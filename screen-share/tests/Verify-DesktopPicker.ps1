$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$buildRoot = Join-Path (Split-Path -Parent $PSScriptRoot) 'build'
$release = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../preview/version.json') -Raw | ConvertFrom-Json
$package = Join-Path $buildRoot "$($release.name) $($release.version)"
$binary = Join-Path $package 'mumble.exe'
$manifest = Get-Content -LiteralPath (Join-Path $package 'version.json') -Raw | ConvertFrom-Json
if ((Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash -ne $manifest.files.'mumble.exe') {
    throw 'The demo executable hash does not match the package.'
}
$directory = (Resolve-Path -LiteralPath (Get-Content -LiteralPath (Join-Path $buildRoot 'desktop-session.txt') -Raw)).Path
$desktop = (Resolve-Path -LiteralPath (Join-Path $buildRoot 'sessions/desktop')).Path
if ((Split-Path -Parent $directory) -ne $desktop -or
    (Split-Path -Leaf $directory) -notmatch ('^' + [regex]::Escape($release.version) + '(-|$)')) {
    throw 'Expected a desktop session for this release.'
}
$address = [uri](Get-Content -LiteralPath (Join-Path $directory 'connection.txt') -Raw)
if ($address.Scheme -ne 'mumble' -or $address.Host -ne '127.0.0.1' -or $address.Port -lt 1024) {
    throw 'The picker check requires a loopback demo server.'
}

$results = (New-Item -ItemType Directory -Force -Path (Join-Path $buildRoot "sessions/validation/$($release.version)")).FullName
$profile = (New-Item -ItemType Directory -Path (Join-Path $results ('desktop-picker-' + [guid]::NewGuid().ToString('N')))).FullName
$database = Join-Path $profile 'mumble.sqlite'
Copy-Item -LiteralPath (Join-Path $directory 'Sharer/mumble.sqlite') -Destination $database
$config = Get-Content -LiteralPath (Join-Path $directory 'Sharer/mumble.json') -Raw | ConvertFrom-Json
$config.misc.database_location = $database.Replace('\', '/')
$configPath = Join-Path $profile 'mumble.json'
$config | ConvertTo-Json -Depth 20 | Set-Content -LiteralPath $configPath -Encoding ascii
$log = Join-Path $profile 'picker.log'
$env:WEBVIEW2_USER_DATA_FOLDER = Join-Path $profile 'WebView2'
$env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = '--allow-loopback-in-peer-connection'
$env:MUMBLE_SCREENSHARE_DEVTOOLS = $null
$env:MUMBLE_SCREENSHARE_TRACE_FILE = $log

Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class PickerWindows {
    delegate bool EachWindow(IntPtr hwnd, IntPtr param);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr hwnd, EachWindow callback, IntPtr param);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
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
}
'@

$root = [System.Windows.Automation.AutomationElement]::RootElement
$children = [System.Windows.Automation.TreeScope]::Children
$descendants = [System.Windows.Automation.TreeScope]::Descendants
$automation = [System.Windows.Automation.AutomationElement]
$invoke = [System.Windows.Automation.InvokePattern]::Pattern
$toggle = [System.Windows.Automation.TogglePattern]::Pattern
function WithName([string]$name) {
    [System.Windows.Automation.PropertyCondition]::new($automation::NameProperty, $name)
}
function ForProcess([int]$id) {
    [System.Windows.Automation.PropertyCondition]::new($automation::ProcessIdProperty, $id)
}
function ReadTrace {
    if (Test-Path -LiteralPath $log) { return Get-Content -LiteralPath $log -Raw }
    return ''
}

$client = Start-Process -FilePath $binary -ArgumentList @('--multiple', '--config', ('"{0}"' -f $configPath),
    '--default-certificate-dir', ('"{0}"' -f $profile), '--locale', 'en_US', '--window-title-ext', '"Screen Share picker check"',
    "mumble://PickerCheck@127.0.0.1:$($address.Port)/") -WindowStyle Normal -PassThru
try {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $toolbar = $null
    $mumble = $null
    $clientCondition = ForProcess $client.Id
    while ($timer.Elapsed.TotalSeconds -lt 22) {
        if ($client.HasExited) { throw 'The isolated Mumble client exited before the test.' }
        if ((ReadTrace) -match 'Active Mumble connection') {
            foreach ($window in $root.FindAll($children, $clientCondition)) {
                $toolbar = $window.FindFirst($descendants, (WithName 'Share Screen'))
                if ($null -ne $toolbar -and !$toolbar.Current.IsOffscreen -and $toolbar.Current.IsEnabled -and
                    [PickerWindows]::IsWindowEnabled([IntPtr]$window.Current.NativeWindowHandle)) {
                    $mumble = $window
                    break
                }
            }
        }
        if ($null -ne $mumble) { break }
        Start-Sleep -Milliseconds 250
    }
    if ($null -eq $mumble) {
        $titles = @($root.FindAll($children, $clientCondition) | ForEach-Object { $_.Current.Name })
        throw "The isolated client did not expose an enabled Share Screen toolbar button. Open windows: $titles"
    }
    $owner = [IntPtr]$mumble.Current.NativeWindowHandle
    if ([PickerWindows]::PaneVisible($owner)) { throw 'The share pane was already visible.' }
    [void][PickerWindows]::SetForegroundWindow($owner)
    $pattern = $null
    if ($toolbar.TryGetCurrentPattern($invoke, [ref]$pattern)) { $pattern.Invoke() }
    elseif ($toolbar.TryGetCurrentPattern($toggle, [ref]$pattern)) { $pattern.Toggle() }
    else { throw 'Unable to invoke the Mumble toolbar.' }

    $timer.Restart()
    while ($timer.Elapsed.TotalSeconds -lt 12) {
        $trace = ReadTrace
        $windows = @($mumble)
        if ($trace -match 'Browser PID (\d+)') {
            $windows += @($root.FindAll($children, (ForProcess ([int]$Matches[1]))))
        }
        foreach ($window in $windows) {
            $cancel = $window.FindFirst($descendants, (WithName 'Cancel'))
            if ($null -eq $cancel -or $cancel.Current.IsOffscreen) { continue }
            $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
            $parent = $walker.GetParent($cancel)
            for ($depth = 0; $null -ne $parent -and $depth -lt 5; $depth++) {
                $dialog = $parent.Current.Name -match '(choose|select).*(share|screen|window)|share your screen'
                $confirm = $parent.FindFirst($descendants, (WithName 'Share'))
                if ($dialog -or ($null -ne $confirm -and !$confirm.Current.IsOffscreen)) { break }
                $parent = $walker.GetParent($parent)
            }
            if ($depth -eq 5 -or $null -eq $parent -or !$cancel.TryGetCurrentPattern($invoke, [ref]$pattern)) { continue }
            if ($trace -notmatch 'Native share picker dispatch' -or $trace -match 'Native share picker settled') { continue }
            if ([regex]::Matches($trace, 'Native share toolbar clicked').Count -ne 1 -or
                [regex]::Matches($trace, 'Native share picker dispatch accepted').Count -ne 1) {
                throw 'Expected the picker to open on exactly one toolbar click.'
            }
            if ([PickerWindows]::PaneVisible($owner)) { throw 'The split pane opened before source selection.' }
            Write-Output 'Visible Windows source picker detected via desktop accessibility.'
            $pattern.Invoke()
            $timer.Restart()
            while ($timer.Elapsed.TotalSeconds -lt 5 -and (ReadTrace) -notmatch 'Native share picker settled closed') {
                Start-Sleep -Milliseconds 150
            }
            if ((ReadTrace) -notmatch 'Native share picker settled closed' -or [PickerWindows]::PaneVisible($owner)) {
                throw 'Cancel did not settle with the normal Mumble layout.'
            }
            Write-Output 'Picker canceled. The share pane stayed closed.'
            return
        }
        if ($trace -match 'Native share picker settled') { break }
        Start-Sleep -Milliseconds 200
    }
    throw 'Desktop accessibility did not detect the visible Windows source picker.'
} finally {
    ReadTrace | Write-Output
    if (!$client.HasExited) {
        [void]$client.CloseMainWindow()
        if (!$client.WaitForExit(3500)) { Stop-Process -InputObject $client }
    }
}
