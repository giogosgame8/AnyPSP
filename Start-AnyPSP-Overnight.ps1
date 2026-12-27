param(
    [ValidateRange(1, 72)][int]$Hours = 8,
    [string]$BaseUrl = 'http://127.0.0.1:8080/v1',
    [string]$ModelId,
    [switch]$PrepareOnly
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$promptPath = Join-Path $root 'OVERNIGHT_PROMPT.md'
if (-not (Test-Path (Join-Path $root 'opencode.json')) -or -not (Test-Path $promptPath)) {
    throw 'Place this script, opencode.json and OVERNIGHT_PROMPT.md in the AnyPSP repository root.'
}
$uri = [Uri]$BaseUrl
if ($uri.Scheme -ne 'http' -or -not $uri.IsLoopback -or $uri.AbsolutePath.TrimEnd('/') -ne '/v1' -or $uri.UserInfo) {
    throw 'BaseUrl must be a loopback HTTP address ending in /v1.'
}
$key = $env:STRATA_API_KEY
if (-not $key) {
    $statePath = Join-Path $HOME '.strata\data\state.json'
    if (Test-Path $statePath) {
        $state = Get-Content -Raw $statePath | ConvertFrom-Json
        $key = [string]$state.serving.apiKey
    }
}
if (-not $key) { $key = 'strata-local' }
try {
    $inventory = Invoke-RestMethod -Uri ($BaseUrl.TrimEnd('/') + '/models') -Headers @{ Authorization = "Bearer $key" } -TimeoutSec 10
} catch {
    throw 'Strata model list is unavailable. Load Muse-Glimmer in Strata and start its local server first. If authentication is enabled, set STRATA_API_KEY to the server key. No inference was requested.'
}
$models = @($inventory.data | Where-Object { $_.id })
if ($ModelId) {
    $matches = @($models | Where-Object { $_.id -eq $ModelId })
} else {
    $matches = @($models | Where-Object { $_.id -match '(?i)glimmer|muse' })
}
if ($matches.Count -ne 1) {
    throw 'Could not uniquely identify Muse-Glimmer. Check the loaded Strata model or supply its exact advertised ID with -ModelId.'
}
$selected = $matches[0]
if ($selected.id -notmatch '(?i)glimmer|muse' -and -not $ModelId) { throw 'The loaded model is not Muse-Glimmer.' }
$context = $selected.context_length
if (-not $context) { $context = $selected.max_model_len }
if ($context -and [long]$context -lt 131072) {
    throw "Strata reports a $context token context. Set the model to 128K in Strata or adjust the limits in opencode.json to match before launching."
}
if (-not $context) { Write-Warning 'Strata did not report a context limit. Confirm the configured 128K context in Strata.' }
Write-Host "Strata model: $($selected.id)"
if ($PrepareOnly) {
    Write-Host 'Metadata check complete. OpenCode and inference were not started.'
    return
}
$command = Get-Command opencode -ErrorAction Stop
$gitDirectory = (& git -C $root rev-parse --absolute-git-dir).Trim()
if ($LASTEXITCODE -ne 0 -or -not $gitDirectory) { throw 'This directory must be a Git checkout.' }
$logDirectory = Join-Path $gitDirectory 'overnight-logs'
New-Item -ItemType Directory -Force -Path $logDirectory | Out-Null
$oldBase = $env:STRATA_BASE_URL
$oldModel = $env:STRATA_MODEL_ID
$oldKey = $env:STRATA_API_KEY
$deadline = (Get-Date).AddHours($Hours)
$pass = 0
$failures = 0
$stagnant = 0
$previous = ''
try {
    $env:STRATA_BASE_URL = $BaseUrl.TrimEnd('/')
    $env:STRATA_MODEL_ID = [string]$selected.id
    $env:STRATA_API_KEY = $key
    Push-Location $root
    try {
        do {
            $pass++
            $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
            $log = Join-Path $logDirectory "pass-$pass-$stamp.log"
            Write-Host "Starting pass $pass. Log: $log"
            # A fresh session reads the durable checkpoint from the previous pass.
            $request = 'Read OVERNIGHT_PROMPT.md and carry out the overnight work. Read docs/dev/OVERNIGHT_STATUS.md if it exists. Continue with the next useful task and keep the checkpoint current.'
            $ErrorActionPreference = 'Continue'
            & $command.Source run --standalone --agent build --model strata/glimmer $request 2>&1 | Tee-Object -FilePath $log
            $exitCode = $LASTEXITCODE
            $ErrorActionPreference = 'Stop'
            if ($exitCode -ne 0) {
                $failures++
                Write-Warning "OpenCode exited with code $exitCode. See $log"
                if ($failures -ge 3) { throw 'Three consecutive OpenCode failures. Review the logs before restarting.' }
                Start-Sleep -Seconds 15
                continue
            }
            $failures = 0
            $statusFile = Join-Path $root 'docs\dev\OVERNIGHT_STATUS.md'
            $checkpoint = if (Test-Path $statusFile) { (Get-FileHash $statusFile -Algorithm SHA256).Hash } else { '' }
            $diff = (& git -C $root diff --no-ext-diff | Out-String)
            $status = (& git -C $root status --porcelain=v1 | Out-String)
            $fingerprint = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes("$checkpoint`n$status`n$diff"))
            if ($fingerprint -eq $previous) { $stagnant++ } else { $stagnant = 0 }
            $previous = $fingerprint
            if ($stagnant -ge 3) {
                Write-Warning 'Three passes produced no new checkpoint or tracked changes. Stopping to avoid repeated unproductive work.'
                break
            }
        } while ((Get-Date) -lt $deadline)
    } finally { Pop-Location }
} finally {
    $env:STRATA_BASE_URL = $oldBase
    $env:STRATA_MODEL_ID = $oldModel
    $env:STRATA_API_KEY = $oldKey
}
