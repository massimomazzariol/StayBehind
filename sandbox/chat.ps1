# The window that disturbs in the demo: a made-up "Chat" that waits minimized and, when the file $signal appears, comes
# forward by itself with the caret in its reply box, as some real programs do. A polite window would prove nothing:
# Windows alone keeps it behind. Restoring itself and AttachThreadInput both stole the focus 10 times out of 10 in the
# lab (F18 in lab/FINDINGS.md).
param([string]$signal)
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing @'
using System; using System.Runtime.InteropServices; using System.Windows.Forms;
public class ChatForm : Form {
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
  // over the lower part of Notes: its text stays in view
  public static readonly System.Drawing.Rectangle Place = new System.Drawing.Rectangle(300, 170, 580, 330);
  [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, IntPtr pid);
  [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool on);
  [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
  [DllImport("shell32.dll", CharSet = CharSet.Unicode)] static extern int SetCurrentProcessExplicitAppUserModelID(string id);
  public ChatForm() { SetCurrentProcessExplicitAppUserModelID("StayBehind.Demo.Chat"); }   // a taskbar button of its own
  // drop shadow: a window class different from the one of Notes, which the demo marks as the user's window
  protected override CreateParams CreateParams { get { var p = base.CreateParams; p.ClassStyle |= 0x20000; return p; } }
  public void Steal() {
    WindowState = FormWindowState.Normal;
    Bounds = Place;   // again: the Sandbox changed size since, and Windows moved the minimized window
    uint front = GetWindowThreadProcessId(GetForegroundWindow(), IntPtr.Zero), me = GetCurrentThreadId();
    AttachThreadInput(me, front, true); SetForegroundWindow(Handle); BringWindowToTop(Handle); AttachThreadInput(me, front, false);
    // the keyboard alone can come without the window being drawn on top (seen in a recording)
    if (GetForegroundWindow() == Handle) { TopMost = true; TopMost = false; }
  }
}
'@
$f = New-Object ChatForm
$f.Text = 'Chat'; $f.Icon = [System.Drawing.SystemIcons]::Information
$f.StartPosition = 'Manual'; $f.Bounds = [ChatForm]::Place
$f.WindowState = 'Minimized'
$reply = New-Object System.Windows.Forms.TextBox
$reply.Multiline = $true; $reply.Dock = 'Bottom'; $reply.Height = 80
$reply.Font = New-Object System.Drawing.Font('Segoe UI', 16)
$text = New-Object System.Windows.Forms.Label
$text.Dock = 'Fill'; $text.Padding = '12, 12, 12, 12'; $text.BackColor = 'LightYellow'
$text.Font = New-Object System.Drawing.Font('Segoe UI', 16)
$text.Text = "Anna: are we still on for tonight?`n`nYour reply:"; $text.TextAlign = 'BottomLeft'
$f.Controls.Add($text); $f.Controls.Add($reply); $f.ActiveControl = $reply
$t = New-Object System.Windows.Forms.Timer
$t.Interval = 50
$t.Add_Tick({ if (Test-Path $signal) { $t.Stop(); $f.Steal() } })
$t.Start()
[System.Windows.Forms.Application]::Run($f)
