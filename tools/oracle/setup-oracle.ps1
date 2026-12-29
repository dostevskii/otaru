# Creates the oracle venv inside the pinned spektrafilm checkout and verifies rawpy's LibRaw version.
# Plan 10 (P10-R7): the pin and the folder are parameters; the defaults are the 28bf883 worktree beside the 3bb2c2d
# checkout (devtools\spektrafilm-oracle, which this script must not be run against any more).
param([string]$Pin = '28bf883e1672e884307edc75852549376e13644e', [string]$Dir = "$env:USERPROFILE\devtools\spektrafilm-oracle-28bf883")
$ErrorActionPreference = 'Stop'   # $pin and $dir below are these parameters (PowerShell names ignore case)
$uv = "$env:USERPROFILE\.local\bin\uv.exe"
$py = "$dir\.venv\Scripts\python.exe"

$head = (git -C $dir rev-parse HEAD).Trim()
if ($head -ne $pin) { throw "oracle checkout is at $head, expected $pin" }

$lock = Join-Path $PSScriptRoot 'requirements.lock'

if (-not (Test-Path $py)) {
    & $uv venv --python 3.13 "$dir\.venv"
    if ($LASTEXITCODE -ne 0) { throw 'uv venv failed' }
}
# Third-party versions come from the lock file (the ones that produced the M0 numbers); the oracle itself is installed without dependency resolution.
& $uv pip install --python $py --require-hashes -r $lock
if ($LASTEXITCODE -ne 0) { throw 'uv pip install --require-hashes -r requirements.lock failed' }
& $uv pip install --python $py --no-deps -e $dir
if ($LASTEXITCODE -ne 0) { throw 'uv pip install -e failed' }

$lr = (& $py -c "import rawpy; print(rawpy.libraw_version)").Trim()
if ($lr -ne '(0, 22, 0)') { throw "rawpy LibRaw is $lr, expected (0, 22, 0)" }
Write-Output "oracle ready: spektrafilm $($pin.Substring(0,7)), rawpy LibRaw $lr"
