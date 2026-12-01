# PID1 직행 명세 — 안드로이드를 데비안/LXC 없이 커널 PID1 로

> **목적**: 더 큰 빌드 머신에서 이 경로를 직접 시도하기 위한 명세. 현재 undroid 본선(Waydroid+LXC)과 별개 트랙.
> **요약**: 가능은 하나 AOSP vendor 를 aarch64+virtio-gpu 로 새로 빌드해야 한다. 보수적으로 **엔지니어 2~6주**, AOSP 체크아웃 **~250GB**, RAM 32~64GB 권장. 이 Mac 의 lima VM(16GB/60GB)에서는 불가.

## 질문

데비안·LXC 없이 Android 유저스페이스를 wasm 커널의 **PID1** 로 직접 부팅할 수 있나? Waydroid 를 LXC 로 감싸는 대신, Android init 이 곧 init 이 되게.

## 왜 Waydroid vendor 를 그대로 PID1 로 못 쓰나

- Waydroid 의 `vendor.img`(MAINLINE)는 **Wayland hwcomposer** 를 쓴다 (`android.hardware.graphics.composer` 가 libwayland 클라이언트로 동작). 로그: `hwcomposer: WAYLAND_DISPLAY: wayland-0`. → PID1 로 올려도 결국 외부 Wayland 컴포지터가 필요하다 (직행의 이점이 사라짐).
- Android first-stage init 은 보통 **SELinux**(정책 로드), `/system`·`/vendor` 마운트, uevent, fstab(super 파티션/dm-verity)을 요구. unkernel 커널엔 **SELinux·dm-verity·device-mapper 가 없다** (`/sys/fs/selinux` 없음 → permissive 로도 못 감). Waydroid 가 LXC 로 감싸는 이유가 바로 이 호스트 커널 비호환을 흡수하기 위해서다 (binderfs 네임스페이스, cgroup 등).

## 바꿔야 할 것 (난이도 순)

### 1. 그래픽 vendor 교체 — Wayland HWC → drm_hwcomposer + minigbm

virtio-gpu(`/dev/dri/card0`, KMS dumb buffer)에 붙는 vendor 를 새로 빌드.

- **소스**: AOSP `external/drm_hwcomposer`, `external/minigbm`(gbm backend), Mesa(virgl/llvmpipe) 또는 SwiftShader(Vulkan).
- **unkernel 제공**: virtio-gpu KMS + dumb buffer, renderD128(virgl, 페이지 WebGL2 필요). (`.agents/kernel/devices.md`)
- **난관(미검증)**: unkernel virtio-gpu 는 `ACCESS_PLATFORM` 없음·간단 모델. gralloc 이 요구하는 buffer import/export(gbm BO → DRM prime fd)가 이 DRM 드라이버에서 되는지 확인 필요.

### 2. Android 플랫폼을 aarch64 로 새로 빌드 — cuttlefish 보드 포팅

- **cuttlefish**(`device/google/cuttlefish`)는 virtio-gpu / drm_hwcomposer / gralloc_minigbm 를 쓰는 **유일한 공식 레퍼런스**. 단 crosvm VMM 전제(vsock, virtio-input, virtio-console, ranchu HAL 일부) → unkernel 장치에 맞게 보드 설정 수정.
- **규모**: AOSP 전체 체크아웃 ~250GB, `repo sync` 수 시간. `lunch aosp_cf_arm64_...` 빌드 2~8시간(머신 의존).
- 커널 설정(binder, ashmem/memfd, virtio-gpu, vsock)은 undroid 에서 이미 확보 → 재사용.

### 3. init / fstab / SELinux

- first-stage init 을 ramdisk 기반으로. SELinux 끄기: `androidboot.selinux=permissive` 로는 부족(커널에 selinuxfs 없음) → 빌드 플래그 `ALLOW_PERMISSIVE_SELINUX` / `BUILD_BROKEN_...` 로 enforcing 요구 제거.
- super.img(dynamic partitions) 대신 raw `system`/`vendor` 파티션.

### 4. 입력

- kwinput(evdev `event0` 키보드 / `event1` 마우스 / `event2` 태블릿)을 Android InputReader 가 읽게 IDC/키레이아웃 추가.
- 주의: **kwinput 장치는 디스플레이가 있을 때만 생긴다** → virtio-gpu KMS 가 먼저 떠야 함.

## 활용 가능한 unkernel 장치 (참고)

| 장치 | 경로 | 용도 |
|---|---|---|
| virtio-gpu DRM | `/dev/dri/card0` (KMS dumb) + `renderD128`(virgl) | drm_hwcomposer 타깃 |
| kwfb | `/dev/fb0` (XRGB8888, mmap, ~50Hz, vsync 없음, 단일 프로그램) | fbdev — Android 13 은 fbdev HWC 없음, 부적합 |
| kwinput | `event0/1/2` | InputReader |
| binderfs | mount `-t binder` | servicemanager |
| kwshm + wland | `wayland-0` | (직행이 피하려는 Wayland 경로) |

## 현실성 결론

- **이 레포 범위(이 Mac)에선 비현실적.** 최소 PoC(부팅 로그)조차 AOSP arm64 cuttlefish 트리 체크아웃 + 커스텀 보드 + vendor 빌드가 선행(디스크 250GB+, RAM 32~64GB). drm_hwcomposer ↔ unkernel virtio-gpu 호환은 코드를 고쳐가며 맞춰야 하는 미지수.
- 반면 **Waydroid(LXC) 경로는 이미 안드로이드 13 부팅 + 브라우저 표시까지 달성**. 직행의 이점(LXC 오버헤드 제거)은 작고, 잃는 것(검증된 Waydroid 자동화)은 크다.
- **권장 순서**: (a) Waydroid 경로 스냅샷 복원으로 "열면 바로 폰"(본선), (b) 장비 확보 시 이 명세로 PID1 PoC.

전체 조사 원문: [experiment-log.md](experiment-log.md) §10d, §12.
