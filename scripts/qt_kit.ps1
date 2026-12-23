# Runs qt_kit.bat and keeps its QT_ROOT_DIR and PATH in the calling PowerShell session: a batch file runs in a child cmd.exe.
# On failure the environment is unchanged and $LASTEXITCODE is the batch file's exit code.

# Messages go to stderr: stdout carries only the variables
cmd /c "call `"$PSScriptRoot\qt_kit.bat`" 1>&2 && set" | ForEach-Object {
	if ($_ -match '^(QT_ROOT_DIR|PATH)=(.*)$') { Set-Item -LiteralPath "Env:$($Matches[1])" -Value $Matches[2] }
}
