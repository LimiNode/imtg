# Windows PowerShell 5.1+. Private trial only; never supply a secret as a parameter.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][ValidatePattern('^[1-9][0-9]{0,15}$')][string]$BotId,
    [Parameter(Mandatory)][ValidatePattern('^[1-9][0-9]{0,15}(,[1-9][0-9]{0,15}){0,15}$')][string]$Users,
    [string]$Database
)

$ErrorActionPreference = 'Stop'
$binary = Get-Item -LiteralPath $Executable
if ($binary.PSIsContainer -or $binary.Name -notin 'echo-bot.exe','notification-bot.exe','counter-bot.exe') {
    throw 'Select the reviewed echo-bot, counter-bot or notification-bot executable.'
}
$trust = Join-Path $binary.DirectoryName 'curl-ca-bundle.crt'
if (!(Test-Path -LiteralPath $trust -PathType Leaf) -or !(Get-Item -LiteralPath $trust).Length) {
    throw 'Provision a current trusted curl-ca-bundle.crt beside the executable.'
}
if ($binary.Name -ne 'echo-bot.exe') {
    if (!$Database -or $Database -notmatch '^[A-Za-z]:[\\/]' -or
        $Database -match '[^\x20-\x7e]' -or !(Test-Path -LiteralPath (Split-Path -Parent $Database) -PathType Container)) {
        throw 'Give an absolute ASCII file path under your private trial directory.'
    }
}
if ((Read-Host 'Authorized dedicated test bot and consenting private users, exclusive access? Type YES') -cne 'YES') {
    throw 'Trial not confirmed.'
}

function Read-PrivateValue([string]$Prompt) {
    $secret = Read-Host $Prompt -AsSecureString
    try {
        $pointer = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secret)
        try { return [Runtime.InteropServices.Marshal]::PtrToStringBSTR($pointer) }
        finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($pointer) }
    }
    finally { $secret.Dispose() }
}

$start = New-Object System.Diagnostics.ProcessStartInfo
$start.FileName = $binary.FullName
$start.WorkingDirectory = $binary.DirectoryName
$start.UseShellExecute = $false
if ($binary.Name -eq 'notification-bot.exe') { $start.Arguments = 'run' }
$vars = $start.EnvironmentVariables
foreach ($name in @($vars.Keys)) {
    if ($name -like 'IMTG_TEST_*' -or $name -like 'GUARDIAN_*' -or $name -eq 'IMTG_COUNTER_KEY') {
        $vars.Remove($name)
    }
}
$vars['IMTG_TEST_BOT_ID'] = $BotId
$vars['IMTG_TEST_USERS'] = $Users
if ($binary.Name -ne 'echo-bot.exe') { $vars['IMTG_TEST_DATABASE'] = $Database }
try {
    $vars['IMTG_TEST_BOT_TOKEN'] = Read-PrivateValue 'BotFather token'
    if ($binary.Name -eq 'counter-bot.exe') {
        $vars['IMTG_COUNTER_KEY'] = Read-PrivateValue 'Stable counter signing key (64 hex digits)'
    }
    $child = [Diagnostics.Process]::Start($start)
}
finally {
    $vars.Remove('IMTG_TEST_BOT_TOKEN')
    $vars.Remove('IMTG_COUNTER_KEY')
}
try {
    $child.WaitForExit()
    $result = $child.ExitCode
}
finally { $child.Dispose() }
exit $result
