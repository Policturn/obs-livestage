# usage: bash scripts/obs-dev.sh close <pid> | launch | wait-server
# helpers for driving the portable dev OBS (H:\obs33test\OBS33) from scripts.
# launch prints the pid of the instance it started, and close refuses any pid that
# is not the dev executable: a production OBS running at the same time must never
# be closed by mistake.
OBS_DIR='H:\obs33test\OBS33'
OBS_EXE="$OBS_DIR"'\bin\64bit\obs64.exe'
case "$1" in
  close)
    powershell -NoProfile -Command "\$p = Get-Process -Id $2 -ErrorAction SilentlyContinue; if (-not \$p) { 'gone'; exit 0 }; if (\$p.Path -ne '$OBS_EXE') { 'refused: pid $2 is not the dev OBS (it is ' + \$p.Path + ')'; exit 1 }; \$h = \$p.MainWindowHandle; \$null = \$p.CloseMainWindow(); \$sw = [Diagnostics.Stopwatch]::StartNew(); while (\$sw.Elapsed.TotalSeconds -lt 25) { Start-Sleep -Milliseconds 250; if (-not (Get-Process -Id $2 -ErrorAction SilentlyContinue)) { 'exited cleanly in ' + [math]::Round(\$sw.Elapsed.TotalSeconds, 1) + 's'; exit 0 } }; Add-Type 'using System; using System.Runtime.InteropServices; public class EN { [DllImport(\"user32.dll\")] public static extern bool IsWindowEnabled(IntPtr h); }'; if (-not [EN]::IsWindowEnabled(\$h)) { 'BLOCKED: a dialog is open in the dev OBS (a modal one ignores the close request). Answer or cancel it, then close again'; exit 3 }; 'HUNG: still running after 25s'; exit 1"
    ;;
  launch)
    rm -f "/h/obs33test/OBS33/config/obs-studio/.sentinel/"run_* 2>/dev/null
    # --multi: the production OBS may be running; without it a second instance
    # stops at a dialog. Nothing here hides the window: neither -WindowStyle
    # Minimized nor OBS's --startminimized did on this machine, so the moment the
    # main window exists it is minimized (see below), keeping it off the screen
    # while a stream is running.
    powershell -NoProfile -Command "Add-Type 'using System; using System.Runtime.InteropServices; public class MN { [DllImport(\"user32.dll\")] public static extern bool ShowWindow(IntPtr h, int cmd); [DllImport(\"user32.dll\")] public static extern bool IsIconic(IntPtr h); }'; \$p = Start-Process -FilePath '$OBS_EXE' -WorkingDirectory '$OBS_DIR\bin\64bit' -PassThru -ArgumentList @('--multi'); \$sw = [Diagnostics.Stopwatch]::StartNew(); while (\$sw.Elapsed.TotalSeconds -lt 30) { \$p.Refresh(); \$h = \$p.MainWindowHandle; if (\$h -ne [IntPtr]::Zero) { [void][MN]::ShowWindow(\$h, 6); break }; Start-Sleep -Milliseconds 30 }; Start-Sleep -Milliseconds 300; 'pid=' + \$p.Id; 'window minimized: ' + [MN]::IsIconic(\$p.MainWindowHandle)"
    ;;
  wait-server)
    # The dev instance has a port of its own (set in its plugin settings), so it
    # can run next to the production OBS. Asking the default port instead would
    # be answered by the production plugin and report "up" for the wrong instance.
    port="$(sed -n 's/.*"server_port": *\([0-9]*\).*/\1/p' /h/obs33test/OBS33/config/obs-studio/plugin_config/obs-livestage/settings.json | head -1)"
    for i in $(seq 1 20); do curl -s -m 2 "http://127.0.0.1:${port:-17321}/api/status" >/dev/null 2>&1 && { echo "up after ~$((i*2))s on port ${port:-17321}"; exit 0; }; sleep 2; done; echo "server did not come up on port ${port:-17321}"; exit 1
    ;;
esac
