# Gets this project onto a Windows PC and continues a cloud Claude session there.
# Installs Git and Claude Code only if they are missing. -CheckOnly installs nothing.
param([string]$Session, [switch]$CheckOnly)
$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$repo = 'https://github.com/b3droomf1nds-lang/claude-code'
$branch = 'claude/focused-curie-7g4poc'
$dir = Join-Path $env:USERPROFILE 'face-scanner-project'

function Say($t, $c = 'White') { Write-Host $t -ForegroundColor $c }
function Refresh-Path {
    $env:Path = (@([Environment]::GetEnvironmentVariable('Path', 'Machine'), [Environment]::GetEnvironmentVariable('Path', 'User'), "$env:USERPROFILE\.local\bin") -join ';')
}
function Have($n) { [bool](Get-Command $n -ErrorAction SilentlyContinue) }

if ($CheckOnly) {
    $installer = (Invoke-WebRequest 'https://claude.ai/install.ps1' -UseBasicParsing).StatusCode
    Say "Claude Code installer reachable: $installer"
} else {
    Refresh-Path
    if (-not (Have git)) {
        if (-not (Have winget)) { throw 'Install Git from https://git-scm.com/download/win, then run this again.' }
        Say 'Installing Git...' Cyan
        winget install --id Git.Git -e --source winget
        Refresh-Path
        if (-not (Have git)) { throw 'Git was not found after installing. Restart the PC and run this again.' }
    }
    if (-not (Have claude)) {
        Say "Installing Claude Code with Anthropic's installer..." Cyan
        Invoke-RestMethod 'https://claude.ai/install.ps1' | Invoke-Expression
        Refresh-Path
        if (-not (Have claude)) { throw 'Claude Code was not found after installing. Close this window and run this again.' }
    }
}

if (-not (Test-Path (Join-Path $dir '.git'))) {
    Say "Copying the project to $dir..." Cyan
    git clone --quiet --branch $branch $repo $dir
    if ($LASTEXITCODE) { throw 'The project could not be copied.' }
}
Set-Location $dir
if (-not (Test-Path 'face-scanner\viewer\index.html')) { throw 'The project copy looks incomplete.' }
Say "Project is ready in $dir" Green
if ($CheckOnly) { exit 0 }

if (-not $Session) { throw 'No session was given.' }
Say "`nOpening your chat. Sign in with the SAME Claude account you use now." Cyan
claude --teleport $Session
