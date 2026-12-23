# Gets a Windows PC ready to put Face Scanner on an iPhone.
# Downloads come only from Apple and sideloadly.io. -CheckOnly downloads and verifies without installing.
param([switch]$CheckOnly)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

function Say($t, $c = 'White') { Write-Host $t -ForegroundColor $c }
function Installed($pattern) {
    $keys = 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*', 'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*', 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*'
    foreach ($k in $keys) {
        foreach ($i in @(Get-ItemProperty $k -ErrorAction SilentlyContinue)) {
            if ($i.PSObject.Properties['DisplayName'] -and $i.DisplayName -match $pattern) { return $true }
        }
    }
    return $false
}

$apps = @(
    @{ Name = 'iTunes';     Match = '^iTunes$';    Store = 'AppleInc.iTunes'; Signer = 'Apple Inc'; Url = 'https://www.apple.com/itunes/download/win64' },
    @{ Name = 'iCloud';     Match = '^iCloud';     Store = 'AppleInc.iCloud'; Signer = 'Apple Inc'; Url = 'https://updates.cdn-apple.com/2020/windows/001-39935-20200911-1A70AA56-F448-11EA-8CC0-99D41950005E/iCloudSetup.exe' },
    @{ Name = 'Sideloadly'; Match = '^Sideloadly'; Store = $null;             Signer = $null;       Url = 'https://sideloadly.io/SideloadlySetup64.exe' }
)
$tmp = Join-Path $env:TEMP 'FaceScannerSetup'
New-Item -ItemType Directory -Force $tmp | Out-Null
Say 'Getting your PC ready for Face Scanner' Cyan

# The Microsoft Store versions stop Sideloadly from seeing the phone.
foreach ($a in $apps | Where-Object { $_.Store }) {
    $pkg = Get-AppxPackage -Name $a.Store -ErrorAction SilentlyContinue
    if (-not $pkg) { continue }
    Say "`nYou have the Microsoft Store version of $($a.Name). It has to be swapped for Apple's own version." Yellow
    if ($CheckOnly) { continue }
    if ((Read-Host "Remove the Store version of $($a.Name) now? Type Y for yes") -match '^[Yy]') { $pkg | Remove-AppxPackage; Say 'Removed.' Green }
    else { Say 'Left alone. Sideloadly may not see your phone.' Yellow }
}

foreach ($a in $apps) {
    if (-not $CheckOnly -and (Installed $a.Match)) { Say "`n$($a.Name) is already installed." Green; continue }
    Say "`nDownloading $($a.Name)..."
    $file = Join-Path $tmp "$($a.Name)Setup.exe"
    Invoke-WebRequest -Uri $a.Url -OutFile $file -UseBasicParsing
    $sig = Get-AuthenticodeSignature $file
    $who = if ($sig.SignerCertificate) { $sig.SignerCertificate.Subject } else { 'nobody' }
    Say ("  {0:N0} MB, signature {1}, signed by {2}" -f ((Get-Item $file).Length / 1MB), $sig.Status, $who)
    if ($a.Signer -and ($sig.Status -ne 'Valid' -or $who -notmatch $a.Signer)) { throw "$($a.Name) isn't signed by Apple, so it was not opened." }
    if ($CheckOnly) { continue }
    Say "Installing $($a.Name). Click through its windows, then come back here."
    Start-Process $file -Wait
    if (Installed $a.Match) { Say "$($a.Name) is installed." Green } else { Say "$($a.Name) doesn't look installed. You can run this setup again." Yellow }
}

$ipa = Join-Path $PSScriptRoot 'FaceScanner.ipa'
if ($CheckOnly) { Say "`nCheck finished." Green; exit 0 }
Say "`nYour PC is ready." Green
Say 'If an installer asked for a restart, restart before the next part.' Yellow
Say "`nPlug in your iPhone, unlock it and tap Trust. Waiting up to 3 minutes..." Cyan
$found = $false
for ($i = 0; $i -lt 90 -and -not $found; $i++) {
    $found = [bool](Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.FriendlyName -match 'Apple Mobile Device|Apple iPhone' })
    if (-not $found) { Start-Sleep 2 }
}
if ($found) { Say 'Your iPhone is connected.' Green } else { Say 'No iPhone seen yet. Try another cable or USB port, and check that the phone is unlocked.' Yellow }
if (Test-Path $ipa) { Start-Process explorer.exe "/select,`"$ipa`"" }
$exe = @("$env:LOCALAPPDATA\Sideloadly\sideloadly.exe", "$env:ProgramFiles\Sideloadly\sideloadly.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($exe) { Start-Process $exe } else { Say 'Open Sideloadly from the Start menu.' }
Say "`nLast step: drag FaceScanner.ipa into Sideloadly, type your Apple ID and click Start." Cyan
