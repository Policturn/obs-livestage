# usage: bash scripts/obs-dev.sh close <pid> | launch | wait-server
# helpers for driving the portable dev OBS (H:\obs33test\OBS33) from scripts
OBS_DIR='H:\obs33test\OBS33'
case "$1" in
  close)
    powershell -NoProfile -Command "\$p = Get-Process -Id $2 -ErrorAction SilentlyContinue; if (-not \$p) { 'gone'; exit 0 }; \$null = \$p.CloseMainWindow(); \$sw = [Diagnostics.Stopwatch]::StartNew(); while (\$sw.Elapsed.TotalSeconds -lt 25) { Start-Sleep -Milliseconds 250; if (-not (Get-Process -Id $2 -ErrorAction SilentlyContinue)) { 'exited cleanly in ' + [math]::Round(\$sw.Elapsed.TotalSeconds, 1) + 's'; exit 0 } }; 'HUNG: still running after 25s'; exit 1"
    ;;
  launch)
    rm -f "/h/obs33test/OBS33/config/obs-studio/.sentinel/"run_* 2>/dev/null
    powershell -NoProfile -Command "Start-Process -FilePath '$OBS_DIR\bin\64bit\obs64.exe' -WorkingDirectory '$OBS_DIR\bin\64bit'; Start-Sleep -Seconds 1; (Get-Process obs64 | Select-Object -First 1).Id"
    ;;
  wait-server)
    for i in $(seq 1 20); do curl -s -m 2 "http://127.0.0.1:17321/api/status" >/dev/null 2>&1 && { echo "up after ~$((i*2))s"; exit 0; }; sleep 2; done; echo "server did not come up"; exit 1
    ;;
esac
