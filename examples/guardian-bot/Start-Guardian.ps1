# Windows PowerShell 5.1+; no secrets on the command line or in the parent environment.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][ValidatePattern('^[1-9][0-9]{0,15}$')][string]$BotId,
    [Parameter(Mandatory)][ValidatePattern('^-[1-9][0-9]{0,15}$')][string]$ChatId,
    [Parameter(Mandatory)][ValidatePattern('^[1-9][0-9]{0,15}$')][string]$OperatorId,
    [Parameter(Mandatory)][string]$TrialDirectory,
    [ValidateSet('L0', 'L1', 'L2')][string]$Level = 'L0',
    [ValidateSet('digits','word','both')][string]$Preset = 'digits',
    [ValidateSet('request','post','both')][string]$Mode = 'both',
    [ValidateSet('ru','en')][string]$Locale = 'ru',
    [switch]$AllowReset,
    [switch]$ObserveMetrics,
    [switch]$Poll,
    [switch]$AuthorizedEnforcement
)

$ErrorActionPreference = 'Stop'
if ($Level -eq 'L2' -and !$AuthorizedEnforcement) {
    throw 'L2 requires separate owner approval and -AuthorizedEnforcement.'
}
if ($AuthorizedEnforcement -and $Level -ne 'L2') {
    throw 'Do not supply enforcement approval to L0/L1.'
}
$binary = Get-Item -LiteralPath $Executable
$folder = Get-Item -LiteralPath $TrialDirectory
if ($binary.PSIsContainer -or $binary.Name -ne 'guardian-bot.exe' -or !$folder.PSIsContainer) {
    throw 'Use the reviewed guardian-bot.exe and a private existing directory.'
}
$trust = Join-Path $binary.DirectoryName 'curl-ca-bundle.crt'
if (!(Test-Path -LiteralPath $trust -PathType Leaf) -or !(Get-Item -LiteralPath $trust).Length) {
    throw 'Provision a current trusted curl-ca-bundle.crt beside guardian-bot.exe.'
}
if ($folder.FullName -match '[^\x20-\x7e]') {
    throw 'Choose an ASCII trial directory for this Windows build.'
}
$database = Join-Path $folder.FullName ("guardian-{0}.mdbx" -f $Level)
if ((Read-Host 'Dedicated test bot, isolated consenting test group, no other poller, manual recovery ready? Type YES') -cne 'YES') {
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
if (!$Poll) { $start.Arguments = 'preflight' }
$vars = $start.EnvironmentVariables
foreach ($name in @($vars.Keys)) {
    if ($name -like 'GUARDIAN_*') { $vars.Remove($name) }
}
$vars['GUARDIAN_CHAT_ID'] = $ChatId
$vars['GUARDIAN_BOT_ID'] = $BotId
$vars['GUARDIAN_OPERATOR_ID'] = $OperatorId
$vars['GUARDIAN_DATABASE'] = $database
$vars['GUARDIAN_TRIAL'] = $Level.ToUpperInvariant()
$vars['GUARDIAN_PRESET'] = $Preset.ToLowerInvariant()
$vars['GUARDIAN_MODE'] = $Mode.ToLowerInvariant()
$vars['GUARDIAN_LOCALE'] = $Locale.ToLowerInvariant()
if ($AllowReset) { $vars['GUARDIAN_RESET'] = 'on' }
if ($ObserveMetrics) { $vars['GUARDIAN_METRICS'] = 'on' }

try {
    $vars['GUARDIAN_BOT_TOKEN'] = Read-PrivateValue 'BotFather token'
    $vars['GUARDIAN_SIGNING_KEY'] = Read-PrivateValue 'Stable signing key (64 hex digits)'
    $child = [Diagnostics.Process]::Start($start)
}
finally {
    $vars.Remove('GUARDIAN_BOT_TOKEN')
    $vars.Remove('GUARDIAN_SIGNING_KEY')
}

try {
    while (!$child.WaitForExit(5000)) {
        if ($ObserveMetrics) {
            $child.Refresh()
            if ($child.HasExited) { break }
            $bytes = 0
            if (Test-Path -LiteralPath $database -PathType Leaf) {
                $bytes = (Get-Item -LiteralPath $database).Length
            }
            Write-Host "guardian.process rss_bytes=$($child.WorkingSet64) cpu_ms=$($child.TotalProcessorTime.TotalMilliseconds) db_bytes=$bytes"
        }
    }
    $result = $child.ExitCode
}
finally { $child.Dispose() }
exit $result
