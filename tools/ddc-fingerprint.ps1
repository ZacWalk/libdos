# libdos by Zac Walker
#
# What ddc, the compiler demu embeds, makes of libdos's own DOS programs, so
# that a change to ddc - a new pin, a sibling checkout's edits - or to the
# programs and their headers that alters what they compile to is seen.
#
#   .\tools\ddc-fingerprint.ps1 -Save     record the current output as expected
#   .\tools\ddc-fingerprint.ps1           compare against what was recorded
#
# A difference is not automatically a failure - a better instruction sequence
# is still a correct one - but it has to be looked at and re-recorded on
# purpose rather than noticed later.

param(
	[switch]$Save,
	[switch]$Release
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
# dd builds the CLI into exe/, with a -d suffix for Debug, and .exe on Windows.
$name = 'demu' + $(if ($Release) { '' } else { '-d' }) + $(if ($env:OS -eq 'Windows_NT') { '.exe' } else { '' })
$cli = [System.IO.Path]::Combine($root, 'exe', $name)
if (-not (Test-Path $cli)) { throw "$cli is not built. Run .\dd.ps1 build first." }

# Each entry is compiled to a .COM or .EXE; the bytes are what is being pinned.
$corpus = @(
	@{ Name = 'bench'; Sources = @('examples/bench/bench.c'); Ext = '.com'; Args = @() },
	@{ Name = 'bench-386'; Sources = @('examples/bench/bench.c'); Ext = '.com'; Args = @('--cpu', '386') },
	@{ Name = 'bench-O0'; Sources = @('examples/bench/bench.c'); Ext = '.com'; Args = @('-O0') },
	@{ Name = 'roundtrip'; Sources = @('examples/bench/roundtrip.c'); Ext = '.com'; Args = @() },
	@{ Name = 'shell'; Sources = @('examples/shell/shell.c'); Ext = '.com'; Args = @() },
	@{ Name = 'hello'; Sources = @('examples/hello/hello.c'); Ext = '.com'; Args = @() },
	@{ Name = 'xtree'; Sources = @('examples/xtree/xtree.c', 'examples/xtree/dosio.c', 'examples/xtree/tree.c', 'examples/xtree/screen.c', 'examples/xtree/ops.c'); Ext = '.exe'; Args = @('--stack', '3072') }
)

$temp = Join-Path ([System.IO.Path]::GetTempPath()) ('libdos-fingerprint-' + [System.IO.Path]::GetRandomFileName())
New-Item -ItemType Directory -Force -Path $temp | Out-Null

$lines = @()
try
{
	foreach ($entry in $corpus)
	{
		$sources = @()
		foreach ($rel in $entry.Sources)
		{
			$full = Join-Path $root $rel
			if (-not (Test-Path $full)) { throw "Corpus source not found for $($entry.Name): $full" }
			$sources += $full
		}

		$out = Join-Path $temp ($entry.Name + $entry.Ext)
		$output = & $cli --cc @sources -o $out @($entry.Args) 2>&1
		if ($LASTEXITCODE -ne 0 -or -not (Test-Path $out))
		{
			$lines += "{0,-16} FAILED: {1}" -f $entry.Name, ($output -join ' ')
			continue
		}

		$bytes = (Get-Item $out).Length
		$hash = (Get-FileHash $out -Algorithm SHA256).Hash.Substring(0, 16)
		$lines += "{0,-16} {1,6} bytes  {2}" -f $entry.Name, $bytes, $hash
	}
}
finally
{
	Remove-Item -Recurse -Force -LiteralPath $temp -ErrorAction SilentlyContinue
}

# What it costs to run in the emulator, which is the half a hash cannot see.
$bench = Join-Path $root 'examples/bench/bench.c'
if (Test-Path $bench)
{
	$report = & $cli --ccbench $bench 2>&1
	foreach ($line in $report)
	{
		if ($line -match '^exit code') { $lines += "{0,-16} {1}" -f 'bench-run', $line }
	}
}

$expected = Join-Path $PSScriptRoot 'ddc-fingerprint.txt'
$text = ($lines -join "`n") + "`n"

if ($Save)
{
	Set-Content -Path $expected -Value $text -NoNewline -Encoding utf8
	Write-Host $text
	Write-Host "Recorded $expected"
	exit 0
}

Write-Host $text
if (-not (Test-Path $expected))
{
	Write-Host 'Nothing recorded yet. Run with -Save.'
	exit 1
}

$before = (Get-Content $expected -Raw) -replace "`r`n", "`n"
if ($before -eq $text)
{
	Write-Host 'Unchanged.'
	exit 0
}

Write-Host 'CHANGED:'
Compare-Object ($before -split "`n") ($text -split "`n") |
	ForEach-Object { Write-Host ("  {0} {1}" -f $_.SideIndicator, $_.InputObject) }
exit 1
