# Tests the Windows installer end to end, silently: a fresh install, the
# privacy choices it saves (see the Privacy page in clementine.nsi.in), an
# upgrade that keeps them, and the uninstall.
#
# It installs Clementine into Program Files for real, so run it as an
# administrator on a computer without Clementine, such as a CI runner:
#
#   ./test-installer.ps1 ClementineSetup-1.4.9.exe

param(
  [Parameter(Mandatory = $true)]
  [string]$Installer
)

$ErrorActionPreference = 'Stop'

$DefaultsKey = 'HKLM:\Software\Clementine\Defaults'
$UninstallKey = `
  'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Clementine'
$InstallDir = Join-Path $env:ProgramFiles 'Clementine'
$Installer = (Resolve-Path $Installer).Path

function Assert-True([bool]$Condition, [string]$Message) {
  if (-not $Condition) { throw "FAILED: $Message" }
  Write-Host "ok: $Message"
}

function Invoke-Installer([string[]]$Arguments) {
  Write-Host "Running $(Split-Path -Leaf $Installer) $($Arguments -join ' ')"
  $process = Start-Process -Wait -PassThru -FilePath $Installer `
    -ArgumentList (@('/S') + $Arguments)
  Assert-True ($process.ExitCode -eq 0) `
    "the installer exits with 0 (got $($process.ExitCode))"
}

# The saved choice, 1 for on and 0 for off, or $null if there's none.
function Get-Choice([string]$Group, [string]$Name) {
  $key = Join-Path $DefaultsKey $Group
  if (-not (Test-Path $key)) { return $null }
  return (Get-ItemProperty $key -Name $Name -ErrorAction SilentlyContinue).$Name
}

function Assert-Choices([int]$CrashReports, [int]$Lyrics, [int]$Info) {
  Assert-True ((Get-Choice 'CrashReporting' 'ask_after_crash') -eq $CrashReports) `
    "crash reports saved as $CrashReports"
  Assert-True ((Get-Choice 'SongInfo' 'online_lyrics') -eq $Lyrics) `
    "lyrics lookup saved as $Lyrics"
  Assert-True ((Get-Choice 'SongInfo' 'online_info') -eq $Info) `
    "artist and song information saved as $Info"
}

function Assert-Installed {
  Assert-True (Test-Path (Join-Path $InstallDir 'clementine.exe')) `
    'clementine.exe is installed'
  Assert-True (Test-Path (Join-Path $InstallDir 'Uninstall.exe')) `
    'the uninstaller is installed'
  Assert-True (Test-Path $UninstallKey) 'the uninstall entry is registered'
}

if ((Test-Path $UninstallKey) -or (Test-Path $DefaultsKey)) {
  throw 'Clementine is already installed here: run this on a clean computer'
}

Write-Host '--- Fresh install'
Invoke-Installer @()
Assert-Installed
Assert-Choices 1 1 1

# Each goes through the previous version's uninstaller, which removes the
# saved choices, so they have to be read before it runs.
Write-Host '--- Upgrade, turning lyrics lookup off'
Invoke-Installer @('/NOLYRICS')
Assert-Installed
Assert-Choices 1 0 1

Write-Host '--- Upgrade, keeping the choices'
Invoke-Installer @()
Assert-Installed
Assert-Choices 1 0 1

Write-Host '--- Upgrade, turning everything off'
Invoke-Installer @('/NOCRASHREPORTS', '/NOINFO')
Assert-Installed
Assert-Choices 0 0 0

Write-Host '--- Uninstall'
# _?= runs the uninstaller in place, so this waits for it. It then leaves
# itself behind, as the installer's own upgrades do. NSIS only reads _?= last
# and unquoted, so the arguments are one string: as a list, Start-Process
# would quote the path, and the uninstaller would copy itself elsewhere and
# return at once.
$process = Start-Process -Wait -PassThru `
  -FilePath (Join-Path $InstallDir 'Uninstall.exe') `
  -ArgumentList "/S _?=$InstallDir"
Assert-True ($process.ExitCode -eq 0) `
  "the uninstaller exits with 0 (got $($process.ExitCode))"
Assert-True (-not (Test-Path (Join-Path $InstallDir 'clementine.exe'))) `
  'clementine.exe is removed'
Assert-True (-not (Test-Path $UninstallKey)) 'the uninstall entry is removed'
Assert-True (-not (Test-Path $DefaultsKey)) 'the saved choices are removed'
Remove-Item -Recurse -Force $InstallDir -ErrorAction SilentlyContinue

Write-Host 'All installer tests passed'
