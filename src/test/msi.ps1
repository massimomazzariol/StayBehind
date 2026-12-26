# Checks the tables of the built MSI, read only: nothing is installed. Exit code = number of failed checks.
param([string]$Msi = (Join-Path $PSScriptRoot '..\..\build\StayBehind.msi'))
$ErrorActionPreference = 'Stop'
$installer = New-Object -ComObject WindowsInstaller.Installer
$db = $installer.OpenDatabase((Resolve-Path $Msi).Path, 0)   # 0 = read only
function Get-Rows([string]$Sql, [int]$Columns) {
    $view = $db.OpenView($Sql); [void]$view.Execute()
    while ($r = $view.Fetch()) { , @(1..$Columns | ForEach-Object { $r.StringData($_) }) }
    [void]$view.Close()
}
$script:failed = 0
function Test-Rule([bool]$Ok, [string]$What) {
    if ($Ok) { "ok    $What" } else { "FAIL  $What"; $script:failed++ }
}

# Repair closes the icon, so its Finish button must be able to open it again
$launch = @(Get-Rows "SELECT ``Condition`` FROM ``ControlEvent`` WHERE ``Dialog_``='ExitDialog' AND ``Argument``='LaunchTray'" 1)
"      LaunchTray condition: $($launch | ForEach-Object { $_[0] })"
Test-Rule ($launch.Count -and -not ($launch | Where-Object { $_[0] -notmatch 'Repair' })) 'after a repair the icon can start again'

# the previous scope is a default for the wizard: set again in the execute sequence it would undo the user's choice
$set = @(Get-Rows "SELECT ``Action``,``Type``,``Target`` FROM ``CustomAction`` WHERE ``Source``='SCOPE'" 3)
$bad = foreach ($a in $set) {
    foreach ($s in Get-Rows "SELECT ``Condition``,``Sequence`` FROM ``InstallExecuteSequence`` WHERE ``Action``='$($a[0])'" 2) {
        "      $($a[0]) type=$($a[1]) sets SCOPE=$($a[2]) at $($s[1]) if: $($s[0])"
        # type bits 256 (first sequence only) or a condition on the choice keep the user's one
        if (-not ([int]$a[1] -band 256) -and $s[0] -eq 'OLDSCOPEALL') { $undo = $true }
    }
}
$bad
Test-Rule (-not $undo) 'an update from "everyone" to "only me" keeps the choice made in the wizard'

# the search for files in use: fast, with nothing of ours open, and with no way to close the user's programs
$order = @{}
Get-Rows "SELECT ``Action``,``Sequence`` FROM ``InstallExecuteSequence``" 2 | ForEach-Object { $order[$_[0]] = [int]$_[1] }
Test-Rule ($order['CloseIcon'] -and $order['CloseIcon'] -lt $order['InstallValidate']) 'the icon closes before the search for files in use'
$rm = @(Get-Rows "SELECT ``Value`` FROM ``Property`` WHERE ``Property``='MSIRESTARTMANAGERCONTROL'" 1)
Test-Rule ($rm.Count -and $rm[0][0] -eq 'DisableShutdown') 'the fast search is used, and it closes nothing'
$fast = @(Get-Rows "SELECT ``Value`` FROM ``Property`` WHERE ``Property``='MSIFASTINSTALL'" 1)
Test-Rule ($fast.Count -and ([int]$fast[0][0] -band 1)) 'no restore point: after one, the UAC prompt stops responding'
$detail = @(Get-Rows "SELECT ``Dialog_`` FROM ``EventMapping`` WHERE ``Event``='ActionData'" 1)
$ui = @{}
Get-Rows "SELECT ``Action``,``Sequence`` FROM ``InstallUISequence``" 2 | ForEach-Object { $ui[$_[0]] = [int]$_[1] }
Test-Rule ($ui['StepsDlg'] -gt $ui['ProgressDlg'] -and $ui['StepsDlg'] -lt $ui['ExecuteAction'] -and ($detail | Where-Object { $_[0] -eq 'StepsDlg' })) 'the progress page says which file or service it is working on'
$page = @(Get-Rows "SELECT ``Dialog`` FROM ``Dialog`` WHERE ``Dialog``='MsiRMFilesInUse'" 1)
Test-Rule (-not $page.Count) 'no page offers to close the programs of the user'
$folder = @(Get-Rows "SELECT ``Condition`` FROM ``Wix4RemoveFolderEx``" 1)
Test-Rule ($folder.Count -and $folder[0][0] -match 'NOT UPGRADINGPRODUCTCODE') 'an update leaves the hook copies used by other programs alone'

# order of the steps before the files are replaced (for a slow setup)
'      Execute order: ' + ((Get-Rows "SELECT ``Action``,``Sequence`` FROM ``InstallExecuteSequence`` ORDER BY ``Sequence``" 2 |
    Where-Object { $_[0] -match 'CloseIcon|InstallValidate|CloseApplications|RemoveExisting|StopServices|InstallFiles|RemoveFoldersEx' } |
    ForEach-Object { "$($_[0])=$($_[1])" }) -join ', ')
"$script:failed failed"
exit $script:failed
