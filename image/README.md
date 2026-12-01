# image/ — Waydroid 자동시작 스크립트

우리가 만든 것. BUILD.md §4 참고.

- `kw-waydroid.init` → 게스트의 `/etc/init.d/kw-waydroid` (S02). 부팅 시 `kw-waydroid-start` 를 setsid 로 실행.
- `kw-waydroid-start` → `/usr/local/sbin/kw-waydroid-start`. compositor 선택(페이지 Wayland `kw.wayland=1` 또는 headless weston) → `waydroid container start` → 세션 D-Bus 버스 → `waydroid session start` → `boot_completed` 대기 → `waydroid show-full-ui`. `/data/waydroid/scrcpy` 가 있으면 scrcpy-server + socat(127.0.0.1:27183)도.
- `bindertest.c` → binder IPC 검증용(aarch64 정적 빌드). `/dev/binderfs/{binder,hwbinder}` 에서 ping→pong PASS.
