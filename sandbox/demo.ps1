# Runs INSIDE Windows Sandbox (started by run-demo.ps1 on the host). A clean, throw-away Windows:
#   phase A: a "Notes" window gets typed into while another window opens by itself, WITHOUT StayBehind!
#   phase B: StayBehind! installed, same scene again
# It talks to the host through marker files in C:\sb\out (the host records the Sandbox window between them).
# Typing and the click on Notes are simulated; the window that disturbs is chat.ps1. The script
# checks who is in front at the end of each scene, so a recording always shows what its name says.
$ErrorActionPreference = 'Stop'
$out = 'C:\sb\out'
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class W {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, string t);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool SystemParametersInfoW(uint a, uint n, string s, uint f);
  [DllImport("user32.dll")] static extern bool SetSysColors(int n, int[] what, int[] colors);
  public static void PlainDesktop() { SystemParametersInfoW(20, 0, "", 3); SetSysColors(1, new[] { 1 }, new[] { 0x5A3C28 }); }   // small GIFs
  [StructLayout(LayoutKind.Sequential)] struct POINT { public int X, Y; }
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(POINT p);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h, uint what);
  public static bool HasKeyboard(IntPtr h) { return GetForegroundWindow() == h; }
  public static bool Seen(IntPtr h) {   // drawn on top at its centre, where Notes and Chat overlap (2 = GA_ROOT)
    RECT r; GetWindowRect(h, out r); POINT p; p.X = (r.L + r.R) / 2; p.Y = (r.T + r.B) / 2;
    return GetAncestor(WindowFromPoint(p), 2) == h;
  }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindWindowExW(IntPtr p, IntPtr after, string c, string t);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, string l);
  public static void Clear(IntPtr h) { SendMessageW(FindWindowExW(h, IntPtr.Zero, null, null), 0xC, IntPtr.Zero, ""); }   // WM_SETTEXT to its text box
  public static IntPtr Find(string title) { return FindWindowW(null, title); }   // PowerShell turns $null into ""
  public static string Cls(IntPtr h) { var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }
  public static void Click(IntPtr h) {   // into the text area of the window
    RECT r; GetWindowRect(h, out r); SetCursorPos((r.L + r.R) / 2, (r.T + r.B) / 2);
    mouse_event(2, 0, 0, 0, UIntPtr.Zero); mouse_event(4, 0, 0, 0, UIntPtr.Zero);
  }
}
'@

function Mark($name) { Set-Content (Join-Path $out $name) (Get-Date -Format o) }
function WaitHost($name) { while (-not (Test-Path (Join-Path $out $name))) { Start-Sleep -Milliseconds 200 } }
function Type-Slowly($text) {
    foreach ($c in $text.ToCharArray()) {
        $k = if ('+^%~(){}[]'.Contains($c)) { '{' + $c + '}' } else { [string]$c }
        [System.Windows.Forms.SendKeys]::SendWait($k)
        Start-Sleep -Milliseconds 70
    }
}
# PowerShell hides its own console; not Start-Process -WindowStyle Hidden, which would also hide the first window
# the process shows. A fresh Windows is slow at its first PowerShell + WinForms start: generous cap
function Open-Window($script, $title, $arguments) {
    $p = Start-Process powershell -PassThru -RedirectStandardError (Join-Path $out "$title-err.txt") `
        -ArgumentList (@('-WindowStyle', 'Hidden', '-ExecutionPolicy', 'Bypass', '-File', "C:\sb\repo\sandbox\$script") + $arguments)
    for ($i = 0; $i -lt 300 -and [W]::Find($title) -eq [IntPtr]::Zero -and -not $p.HasExited; $i++) { Start-Sleep -Milliseconds 200 }
    if ([W]::Find($title) -eq [IntPtr]::Zero) { throw "$title window did not appear (exited: $($p.HasExited)); see $title-err.txt" }
    return $p
}
function Scene($label, $notes, $front) {
    $chat = Open-Window 'chat.ps1' 'Chat' @(Join-Path $out "$label-now")
    if ([W]::Cls([W]::Find('Chat')) -eq [W]::Cls($notes)) { throw 'Chat and Notes have the same window class: Chat would be trusted too' }
    [W]::Click($notes)
    Start-Sleep -Milliseconds 500
    [W]::Clear($notes)
    Mark "$label-ready"; WaitHost "$label-recording"
    Start-Sleep -Milliseconds 800
    Type-Slowly 'Dear team, the report is almost ready. '
    Mark "$label-now"   # Chat comes forward by itself, in the middle of the mail
    Type-Slowly 'I will send it before lunch, promise.'
    Start-Sleep -Seconds 3
    $h = [W]::Find($front); $keys = [W]::HasKeyboard($h); $seen = [W]::Seen($h)
    if (-not ($keys -and $seen)) { throw "scene ${label}: $front should be in front at the end (has the keyboard: $keys, drawn on top: $seen)" }
    Mark "$label-done"; WaitHost "$label-stopped"
    Stop-Process -Id $chat.Id -ErrorAction SilentlyContinue
}

try {
    Open-Window 'notes.ps1' 'Notes' @() | Out-Null
    $notes = [W]::Find('Notes')
    [W]::PlainDesktop()
    Scene 'A' $notes 'Chat'   # without StayBehind!

    # the script opens and clicks Notes itself (simulated input grants nothing), so StayBehind! would treat it like
    # any window nobody asked for: the lab setting marks the Notes window as "the user's". Chat gets no pass.
    New-Item -ItemType Directory -Force 'C:\ProgramData\StayBehind' | Out-Null
    Set-Content 'C:\ProgramData\StayBehind\config.ini' "[StayBehind]`r`nlab_trusted_class=$([W]::Cls($notes))`r`n"
    $msi = Start-Process msiexec -Wait -PassThru -ArgumentList '/i', 'C:\sb\repo\build\StayBehind.msi', '/qn', '/l*v',
        (Join-Path $out 'setup.txt')
    if ($msi.ExitCode) { throw "StayBehind.msi failed ($($msi.ExitCode)); see setup.txt" }
    # a quiet install does not start the icon (the wizard's last page does): start it, as the user, via Explorer
    Start-Process explorer.exe 'C:\Program Files\StayBehind\StayBehindTray.exe'
    # game detection (WMI) can take a moment on a fresh Windows; the agent starts after it
    for ($i = 0; $i -lt 240 -and -not (Get-Process StayBehindAgent -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 500 }
    if (-not (Get-Process StayBehindAgent -ErrorAction SilentlyContinue)) { throw 'StayBehind! agent did not start' }
    Start-Sleep -Seconds 2

    Scene 'B' $notes 'Notes'   # with StayBehind!
    Copy-Item 'C:\ProgramData\StayBehind\logs\*' $out
    Mark 'finished'
} catch {
    Copy-Item 'C:\ProgramData\StayBehind\logs\*' $out -ErrorAction SilentlyContinue
    Set-Content (Join-Path $out 'error.txt') ($_ | Out-String)
    Mark 'finished'
}
