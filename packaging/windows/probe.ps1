# PowerShell's & returns before a GUI executable exits. Read its output while
# waiting, with a limit because the Windows platform plugin can hang on exit
# in SSH session 0.
function Invoke-LeylineProbe([string]$exe, [string]$option) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $exe
    $info.Arguments = $option
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $process = [System.Diagnostics.Process]::Start($info)
    try {
        $output = $process.StandardOutput.ReadToEndAsync()
        if (-not $process.WaitForExit(30000)) {
            $process.Kill()
            throw "$exe $option hung for 30 seconds. Retry from the desktop."
        }
        $text = $output.Result.Trim()
        if (-not $text -or $process.ExitCode -ne 0) { throw "$exe $option failed ($($process.ExitCode))" }
        return $text
    } finally {
        $process.Dispose()
    }
}
