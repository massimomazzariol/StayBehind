# A plain text window titled "Notes": the window the demo types into (Windows Sandbox has no Notepad).
Add-Type -AssemblyName System.Windows.Forms
$f = New-Object System.Windows.Forms.Form
$f.Text = 'Notes'
$f.Width = 760; $f.Height = 300
$f.StartPosition = 'Manual'; $f.Left = 120; $f.Top = 120
$t = New-Object System.Windows.Forms.TextBox
$t.Multiline = $true; $t.Dock = 'Fill'
$t.Font = New-Object System.Drawing.Font('Segoe UI', 16)
$f.Controls.Add($t)
[System.Windows.Forms.Application]::Run($f)
