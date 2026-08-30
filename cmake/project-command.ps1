#requires -Version 7.4
# dd project command backing script for libdos.
#
# Compiles a C source for DOS with ddc, through demu --ccbench, and runs it in
# the emulator: the program's size, its exit code and the instructions and
# cycles it took. Build the CLI with `dd build` before invoking this.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$request = [Console]::In.ReadLine() | ConvertFrom-Json -AsHashtable
$root = Split-Path $PSScriptRoot
if ($request.schema -ne 1 -or $request.projectRoot -ne $root -or $request.parameters -isnot [hashtable] -or
    $request.dryRun -isnot [bool] -or $request.command -notin @('bench')) {
    throw 'Invalid project-command request.'
}
Set-Location $root

$p = $request.parameters
$config = if ($p.config) { [string]$p.config } else { 'release' }
$suffix = if ($config -eq 'debug') { '-d' } else { '' }
$ext = if ($IsWindows) { '.exe' } else { '' }
$cli = Join-Path $root "exe/demu$suffix$ext"
$cpu = if ($p.cpu) { [string]$p.cpu } else { '8086' }
if ($cpu -notin @('8086', '386')) { throw 'The processor is 8086 or 386.' }

$source = if ($p.source) { [string]$p.source } else { 'dos/bench/bench.c' }
$sourcePath = [IO.Path]::GetFullPath((Join-Path $root $source))
if (-not $sourcePath.StartsWith([IO.Path]::GetFullPath($root), $(if ($IsWindows) { 'OrdinalIgnoreCase' } else { 'Ordinal' }))) {
    throw 'Benchmark source must live inside the project.'
}

$plan = @{ command = 'bench'; cli = $cli; source = $source; cpu = $cpu }

if ($request.dryRun) {
    @{ schema = 1; data = @{ status = 'planned'; plan = $plan }; files = @() } |
        ConvertTo-Json -Depth 10 -Compress | Write-Output
    exit 0
}

if (-not (Test-Path -LiteralPath $cli)) { throw "CLI not built: $cli. Run dd build $config first." }
if (-not (Test-Path -LiteralPath $sourcePath)) { throw "Benchmark source not found: $source" }

$output = & $cli --ccbench $sourcePath --cpu $cpu 2>&1 | Out-String
$code = $LASTEXITCODE
$data = @{ status = 'complete'; plan = $plan; exitCode = $code; output = $output }
# The program's exit code is its answer, not a verdict; demu's own is the verdict.
if ($output -match 'exit code (\d+), (\d+) instructions, (\d+) cycles') {
    $data.answer = [int]$Matches[1]
    $data.instructions = [long]$Matches[2]
    $data.cycles = [long]$Matches[3]
}
@{ schema = 1; data = $data; files = @() } | ConvertTo-Json -Depth 10 -Compress | Write-Output
exit $code
