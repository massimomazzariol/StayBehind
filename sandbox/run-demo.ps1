# Host side: starts a clean Windows Sandbox, lets sandbox\demo.ps1 play the scene twice (without / with StayBehind!)
# and records ONLY the Sandbox window with ffmpeg: docs\demo-without.gif and docs\demo-with.gif.
# Needs: Windows Sandbox feature, ffmpeg on PATH, build\StayBehind.msi (build StayBehind.slnx first).
$ErrorActionPreference = 'Stop'
$kMinGif = 50KB   # an all-black recording of this length is about 8 KB
$kWidth = 1100; $kHeight = 720   # of the Sandbox window: the typed text stays readable in a GIF 720 wide
$repo = Split-Path $PSScriptRoot
$out = Join-Path $env:TEMP 'staybehind-sandbox'
if (Get-Process WindowsSandboxRemoteSession -ErrorAction Ignore) { throw 'close the Windows Sandbox first: only one can run' }
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory $out | Out-Null

$wsb = Join-Path $out 'demo.wsb'
@"
<Configuration>
  <Networking>Disable</Networking>
  <ClipboardRedirection>Disable</ClipboardRedirection>
  <MappedFolders>
    <MappedFolder><HostFolder>$repo</HostFolder><SandboxFolder>C:\sb\repo</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>
    <MappedFolder><HostFolder>$out</HostFolder><SandboxFolder>C:\sb\out</SandboxFolder><ReadOnly>false</ReadOnly></MappedFolder>
  </MappedFolders>
  <LogonCommand><Command>powershell -WindowStyle Hidden -ExecutionPolicy Bypass -File C:\sb\repo\sandbox\demo.ps1</Command></LogonCommand>
</Configuration>
"@ | Set-Content $wsb -Encoding UTF8

function WaitFor($name, $seconds) {
    for ($i = 0; $i -lt $seconds * 5; $i++) {
        if (Test-Path (Join-Path $out 'error.txt')) {
            $extra = Get-Content (Join-Path $out '*-err.txt') -Raw -ErrorAction Ignore
            throw "sandbox: $(Get-Content (Join-Path $out 'error.txt') -Raw)`n$extra"
        }
        if (Test-Path (Join-Path $out $name)) { return }
        Start-Sleep -Milliseconds 200
    }
    throw "timed out waiting for $name"
}

Add-Type @'
using System; using System.Runtime.InteropServices;
public static class DemoWin {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h, int a, out RECT r, int s);
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h, int a, out int v, int s);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);
    [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr h, uint what);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    // physical pixels whatever the DPI awareness of this process (9 = DWMWA_EXTENDED_FRAME_BOUNDS)
    public static RECT Bounds(IntPtr h) { RECT r; DwmGetWindowAttribute(h, 9, out r, 16); return r; }
    // above every other window and resized, or back to normal; the focus does not move (2 = NOMOVE, 0x10 = NOACTIVATE, 1 = NOSIZE)
    public static bool OnTop(IntPtr h, int width, int height) { return SetWindowPos(h, new IntPtr(-1), 0, 0, width, height, 0x12); }
    public static bool Normal(IntPtr h) { return SetWindowPos(h, new IntPtr(-2), 0, 0, 0, 0, 0x13); }
    // process of the first visible window that covers part of it, 0 = none (3 = GW_HWNDPREV, 14 = DWMWA_CLOAKED)
    public static uint CoveredBy(IntPtr h) {
        RECT a = Bounds(h);
        for (IntPtr o = GetWindow(h, 3); o != IntPtr.Zero; o = GetWindow(o, 3)) {
            int cloaked = 0; DwmGetWindowAttribute(o, 14, out cloaked, 4);
            if (!IsWindowVisible(o) || cloaked != 0) continue;
            RECT b = Bounds(o); uint pid;
            if (Math.Max(a.L, b.L) < Math.Min(a.R, b.R) && Math.Max(a.T, b.T) < Math.Min(a.B, b.B)) { GetWindowThreadProcessId(o, out pid); return pid; }
        }
        return 0;
    }
}
'@

function SandboxWindow {
    $p = Get-Process WindowsSandbox* | Where-Object MainWindowHandle -ne 0 | Select-Object -First 1
    if (-not $p) { throw 'the Windows Sandbox window is not there' }
    return $p.MainWindowHandle
}

function CheckUncovered($h, $what) {   # what covers it would end up in a public GIF
    $by = [DemoWin]::CoveredBy($h)
    if ($by) { throw "$what a window of $((Get-Process -Id $by).ProcessName) covers the Windows Sandbox: close it and re-run." }
}

function Record($label, $gif) {
    WaitFor "$label-ready" 300
    $mkv = Join-Path $out "$label.mkv"
    # the window's own DC is black (GPU-drawn), so grab the screen area of the Sandbox window, kept above the others
    # (no focus needed: the typing happens inside it) and checked before and after; fixed length
    # (scene ~17 s, ToGif trims the tail) so ffmpeg closes the file itself (killing it lost every frame); x264 needs even width/height
    $h = SandboxWindow
    if (-not [DemoWin]::OnTop($h, $kWidth, $kHeight)) { throw 'cannot keep the Windows Sandbox window above the others' }
    Start-Sleep -Seconds 3   # the desktop inside takes the new size
    CheckUncovered $h 'before recording:'
    $r = [DemoWin]::Bounds($h)
    $w = ($r.R - $r.L) -band -2; $hgt = ($r.B - $r.T) -band -2
    $ffArgs = @('-y', '-loglevel', 'error', '-f', 'gdigrab', '-framerate', '15', '-t', '40',
                '-offset_x', $r.L, '-offset_y', $r.T, '-video_size', "${w}x${hgt}", '-i', 'desktop',
                '-c:v', 'libx264', '-preset', 'ultrafast', "`"$mkv`"")
    $rec = Start-Process ffmpeg -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $out "$label-ffmpeg.txt") -ArgumentList $ffArgs
    Start-Sleep -Seconds 1
    $start = Get-Date
    Set-Content (Join-Path $out "$label-recording") 'go'
    WaitFor "$label-done" 120
    $seconds = [int]((Get-Date) - $start).TotalSeconds + 2
    try { CheckUncovered $h 'during recording:' } catch { $rec.Kill(); $rec.WaitForExit(); Remove-Item $mkv -ErrorAction Ignore; throw }
    if ($rec.HasExited) { throw "ffmpeg stopped before the scene ended (scene longer than 40 s?): $(Get-Content (Join-Path $out "$label-ffmpeg.txt") -Raw)" }
    $rec.WaitForExit()
    if ((Get-Item $mkv).Length -eq 0) { throw "empty recording: $(Get-Content (Join-Path $out "$label-ffmpeg.txt") -Raw)" }
    Set-Content (Join-Path $out "$label-stopped") 'ok'
    [DemoWin]::Normal($h) | Out-Null
    Write-Host "recorded $label ($seconds s)"
    return @($mkv, $seconds)
}

function ToGif($rec, $gif) {
    $video, $seconds = $rec
    $vf = 'fps=12,scale=720:-1:flags=lanczos,split[s0][s1];[s0]palettegen=max_colors=128[p];[s1][p]paletteuse=dither=bayer'
    $new = Join-Path $out (Split-Path $gif -Leaf)
    & ffmpeg -y -loglevel error -t ($seconds + 1) -i $video -vf $vf $new
    if ($LASTEXITCODE -or (Get-Item $new).Length -lt $kMinGif) { throw "$new is black or empty: $gif was not changed" }
    Copy-Item $new $gif -Force
    Write-Host ("{0}: {1:N1} MB" -f $gif, ((Get-Item $gif).Length / 1MB))
}

Write-Host 'The Windows Sandbox opens and stays above the other windows while it records, twice: about 3 minutes, do not click on it.'
Start-Process WindowsSandbox.exe -ArgumentList "`"$wsb`""
$a = Record 'A'
$b = Record 'B'
WaitFor 'finished' 300
ToGif $a (Join-Path $repo 'docs\demo-without.gif')
ToGif $b (Join-Path $repo 'docs\demo-with.gif')
Write-Host "logs from the sandbox in $out"
