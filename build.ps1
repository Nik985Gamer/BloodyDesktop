# Builds the desktop and the taskbar.
blood build bloodydesktop.main -o BloodyDesktop.exe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
blood build bloodydesktop.taskbar.main -o BloodyTaskbar.exe
exit $LASTEXITCODE
