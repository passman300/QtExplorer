# Starts the packaged program as on a PC without Qt, looks at its window, and closes it.
param([string]$Program, [string]$Screenshot)
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path $Program).Path
$folder = Join-Path ([IO.Path]::GetTempPath()) ("qtx-launch-" + [guid]::NewGuid())
New-Item -ItemType Directory "$folder\data" | Out-Null
'hello' | Set-Content "$folder\hello.txt"

$start = New-Object Diagnostics.ProcessStartInfo $exe, "`"$folder`""
$start.UseShellExecute = $false
$start.WorkingDirectory = $folder
$start.Environment['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
$start.Environment['LOCALAPPDATA'] = "$folder\data" # the index cache of this run
foreach ($name in @($start.Environment.Keys)) {
    if ($name -match '^(QT|Qt\d)') { [void]$start.Environment.Remove($name) }
}
$process = [Diagnostics.Process]::Start($start)
try {
    Start-Sleep 8
    $process.Refresh()
    if ($process.HasExited) { throw "it ended by itself with code $($process.ExitCode)" }
    if ($process.MainWindowHandle -eq 0) { throw 'it has no window' }
    "Window '$($process.MainWindowTitle)', responding: $($process.Responding), $([int]($process.WorkingSet64 / 1MB)) MB"
    if (-not $process.Responding) { throw 'its window does not respond' }
    $foreign = $process.Modules | Where-Object {
        $_.FileName -notlike "$(Split-Path $exe)\*" -and $_.FileName -notlike "$env:SystemRoot\*" }
    $foreign | ForEach-Object { "from elsewhere: $($_.FileName)" }
    if ($foreign | Where-Object { $_.ModuleName -match '^(Qt6|msvcp|vcruntime)' }) { throw 'the package is not complete' }
    try {
        Add-Type -AssemblyName System.Drawing, System.Windows.Forms
        $area = [Windows.Forms.Screen]::PrimaryScreen.Bounds
        $image = New-Object Drawing.Bitmap $area.Width, $area.Height
        [Drawing.Graphics]::FromImage($image).CopyFromScreen(0, 0, 0, 0, $image.Size)
        $image.Save((Join-Path (Get-Location) $Screenshot))
    } catch { "no screenshot: $_" }
    [void]$process.CloseMainWindow()
    if (-not $process.WaitForExit(10000)) { throw 'it did not close' }
    "Closed with code $($process.ExitCode)"
    if ($process.ExitCode -ne 0) { throw 'an exit code other than 0' }
} finally {
    if (-not $process.HasExited) { $process.Kill() }
    Remove-Item -Recurse -Force $folder -ErrorAction SilentlyContinue
}
