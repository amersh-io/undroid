# unkernel + Waydroid 실험 로그

목표: unkernel(브라우저 wasm Linux 커널) 안에서 Waydroid(Android in LXC) 돌리기.

## 1. 클론과 호스트 요구사항 (2026-12-01)
- `git clone https://github.com/pithings/unkernel ~/repos/unkernel-waydroid`
- setup.sh: Linux 호스트 전용 (도구가 ELF 바이너리인지 검사, binaryen 은 x86_64/aarch64-linux 릴리스).
  필요: zig 0.16, node>=24(JSPI), clang>=21(wasm64), cmake ninja gcc flex bison bc e2fsprogs 등, 패치한 lld22 를 소스 빌드.
- 이 Mac: docker/colima/orb/podman/lima 없음. UTM.app 은 있으나 utmctl 이 샌드박스에서 멈춤(Apple Events 권한), VM 목록 접근 불가.
- 결정: `brew install lima` (의존성 없음, sudo 없음, Virtualization.framework) 로 Ubuntu arm64 VM 을 만들어 그 안에서 빌드.

## 2. 빌드 VM (lima)
- `brew install lima` (lima 2.3.0) → `limactl create --name=ukw --cpus=8 --memory=12 --disk=100 --vm-type=vz --mount-none template:ubuntu-24.04`
- VM 안: apt.llvm.org 의 clang-22/lld-22/llvm-22 + cmake ninja flex bison bc m4 e2fsprogs meson 등 (CI release.yml 과 같은 목록),
  zig 0.16.0 (aarch64-linux tarball), node v26.14.0, pnpm. PATH 는 VM 의 `~/env.sh`.
- 레포는 VM 안 `~/unkernel` 에 다시 클론 (macOS APFS 는 대소문자 구분이 없어 리눅스 소스 트리에 부적합). 커밋 ad23026.
- `./setup.sh --check` → All prerequisites found.
- `kernel/build.sh toolchain` (패치한 lld22 소스 빌드, 1925 단계) 백그라운드 실행, 로그 VM `~/toolchain.log`.

## 3. binder 설정 추가
- 커널 트리 준비(build.sh 의 prepare_kernel_tree 와 동일 절차: v7.3.4 shallow fetch + 41개 패치 git am, 브랜치 kw-arm64-user).
- `arch/wasm/configs/kw_defconfig` 끝에 추가하고 마지막 커밋("wasm: add kw_defconfig")에 amend (패치 수 = 커밋 수 유지):
  ```
  CONFIG_ANDROID_BINDER_IPC=y
  CONFIG_ANDROID_BINDERFS=y
  CONFIG_ANDROID_BINDER_DEVICES="binder,hwbinder,vndbinder"
  ```
  Linux 7.3 에는 CONFIG_ANDROID 메뉴 게이트가 없음. 의존성은 MMU && NET 뿐 (둘 다 켜져 있음).
- 코드 검토: binder_alloc.c 는 vm_insert_page + list_lru 만 쓰고 vmap/vm_map_ram 을 쓰지 않음 → VMALLOC_FLAT 제약에 걸리지 않을 것으로 예상.

## 2b. 자원 조정 (코디네이터 지시)
- 이 Mac mini 는 RAM 16GB, 디스크 여유 약 60GB. toolchain(lld22) 빌드 완료(22:12) 후 VM 을 멈추고
  `limactl edit ukw --memory=8 --cpus=6` 로 줄임. 디스크 실사용은 40GB 이하 유지 (`du -sh ~/.lima` 로 확인; 이 시점 9.0G).

## 4. 커널 빌드 결과
- `JOBS=6 kernel/build.sh kernel` (UP 커널) 약 3분. build.sh 의 설정 검사 통과, `.config` 에 세 옵션 모두 그대로 남음.
- `drivers/android/{binderfs,binder,binder_alloc,binder_netlink}.o` 컴파일, 링크 성공, 에러·경고 없음 (패치 불필요).
- vmlinux32.wasm 9,028,617 bytes.
- 이어서 `KW_SMP=0 kernel/build.sh base && kernel/build.sh distro debian alpine` (로그 VM `~/distro.log`).

## 5. 게스트 안 binder 검사 (Node CLI, VM 안)
- `node js/cli.ts --distro none`: `/proc/filesystems` 에 `nodev binder`. `/dev/binder*` 는 없음(BINDERFS 를 켜면 misc 장치 대신 binderfs 에 생김; 정상).
  `mount -t binder binder /dev/binderfs` → binder, binder-control, hwbinder, vndbinder, features.
- 기능 테스트 `waydroid-exp/bindertest.c` (zig cc aarch64-linux-musl 정적): context manager + 클라이언트, BC_TRANSACTION "ping" → BC_REPLY "pong".
  `/dev/binderfs/binder`, `/dev/binderfs/hwbinder` 둘 다 `BINDER-TEST: PASS` (protocol version 8). dmesg 에 `binder: undelivered TRANSACTION_COMPLETE` 한 줄(서버가 reply 의 TC 를 안 읽고 종료해서; 무해).

## 6. 웹 페이지 빌드와 로컬 서버
- VM: `KW_SMP=0 kernel/build.sh base`, `kernel/build.sh distro debian alpine`, `kernel/build.sh datadisk`, `pnpm --filter unkernel-web build` → `web/.output` (108MB, debian.erofs 74MB 포함).
- `.output` 을 Mac 으로 복사: `~/repos/unkernel-waydroid/serve/.output`. 서버: `PORT=8793 HOST=127.0.0.1 node serve/.output/server/index.mjs` (로그 `serve/server.log`). COOP/COEP 헤더 확인.
- ego-browser 로 http://127.0.0.1:8793/ 접속: crossOriginIsolated=true, Debian 이 0.87초에 부팅, 커널 `7.3.4+ #12d47feedea6`(우리 빌드), 콘솔에서 `sudo mount -t binder binder /dev/binderfs` → binder/hwbinder/vndbinder 보임.
  (첫 빌드는 datadisk 템플릿이 없어 "No data disk" 경고 → datadisk 빌드 후 재빌드 필요; 아래 참고)

## 7. Waydroid 설치·초기화 (Node CLI, --mem 3072, 16GB ext4 디스크 /dev/wdb, 영속 data 디스크)
- Debian trixie main 에는 `lxc`(6.0.4)는 있으나 `waydroid`, `python3-gbinder` 는 없음 → `curl https://repo.waydro.id | sudo bash -s trixie` 후 `apt install waydroid` → waydroid 1.6.3, 설치 88초.
- 부팅 시 lxc-net 실패: 커널에 IPv6 없음(`/proc/sys/net/ipv6` 없음), `nft add table inet` → Operation not supported (NF_TABLES_INET 없음). 필수는 아님.
- `lxc-checkconfig` (CONFIG=커널 .config): cgroup device/sched/cpu/memory missing (UP 커널), macvlan/vlan, IP_NF_TARGET_MASQUERADE, XT_TARGET_CHECKSUM, XT_MATCH_COMMENT missing. 네임스페이스는 모두 OK.
- `waydroid init`: CPU 에 AArch32 가 없어 `arm64_only` 이미지를 자동 선택해 직접 다운로드(733MB, ~25MB/s), 검증·압축 해제까지 약 1분. (VM 쪽에서 미리 받아 둔 arm64 이미지는 쓰이지 않음)
  → `ERROR: [Errno 2] No such file or directory: 'modprobe'` (slim 이미지에 kmod 없음). `/usr/local/sbin/modprobe` 에 `exit 0` 스텁을 두고 `waydroid init -f` → 성공.
  binderfs 에 anbox-binder/anbox-hwbinder/anbox-vndbinder 생성됨.
- `waydroid container start`: 컨테이너 매니저(dbus 서비스) 기동, 세션 대기 상태.

## 8. waydroid session start (헤드리스 weston)
- `apt install --no-install-recommends weston` (14.0.2, 58초), `weston --backend=headless --renderer=pixman` → `wayland-0` 소켓 생김.
- s6: `waydroid session start` → `org.freedesktop.DBus.Error.NotSupported: Unable to autolaunch a dbus-daemon without a $DISPLAY for X11` → `dbus-run-session --` 로 감쌈.
- s7: 컨테이너 시작 단계에서 `waydroid-net.sh start` 실패:
  - `/proc/sys/net/ipv6/conf/waydroid0/accept_dad: Directory nonexistent` (커널 IPv6 없음)
  - `iptables v1.8.11 (legacy): can't initialize iptables table 'filter': Table does not exist` (iptables 대안이 legacy 로 잡힘; 커널은 nf_tables 만)
- s8: `update-alternatives --set iptables /usr/sbin/iptables-nft` + waydroid-net.sh 를 "원본 실행, 실패해도 exit 0" 래퍼로 교체.
- 사고: `pkill -x node` 가 s7 의 node 를 못 죽여 s7 과 s8 이 같은 디스크 이미지를 동시에 열었음 → s8.sh 가 0바이트로 깨짐. node 를 pid 로 죽이고 두 이미지 `e2fsck -fy` 후 재실행 (images 는 무사).
- s9: waydroid-net.sh 를 패치 (iptables-legacy→iptables-nft, 각 iptables 규칙에 `|| true`; CHECKSUM 타깃 없음) → 브리지 waydroid0 + dnsmasq 성공.
  overlayfs: `/var/lib/waydroid` 가 루트 overlay(erofs+data 디스크) 위라 `overlay: filesystem on .../overlay_rw/system not supported as upperdir`
  → `/var/lib/waydroid`, `~/.local/share/waydroid` 를 ext4 디스크(/dev/wdb) 로 bind mount → overlay 마운트 성공.
  다음 실패: `Failed to mount "/run/user/1000/pulse/native"` (pulse 소켓 없음).
- s10: `$XDG_RUNTIME_DIR/pulse/native` 빈 파일 생성 → **LXC 컨테이너 RUNNING, Session RUNNING** (Android init 실행됨, load 6.85).
- s11 (세션 시작 60초 후, `lxc-attach ... ps -A`): **Android 13(LineageOS 20) 유저스페이스가 wasm 커널 위에서 실행 중**:
  init, ueventd, logd, servicemanager, hwservicemanager, vndservicemanager (binder 사용), vold, keystore2, netd, zygote64,
  composer/allocator HAL, surfaceflinger(CPU 1분18초, 소프트웨어 렌더), bootanimation, adbd 등.
  logcat: netd 의 iptables-restore(legacy, xt_bpf/policy 매치)·IPv6·XFRM netlink 오류 (커널 기능 없음; 보통 치명적이지 않음).
- 120~300초: zygote64 CPU 6초에서 멈춤, system_server 안 뜸. logcat:
  `Timed out waiting for threads to suspend ... "Jit thread pool worker thread 0"`, `PostZygoteInitGC took 41641ms`, `ZygoteInit took 53720ms`,
  이후 `Verification of ... took 5.890s (2.38 bytecodes/s)` 가 계속 (프레임워크 클래스 검증이 초당 수~수십 바이트코드).
  같은 시간 surfaceflinger 3분16초, bootanimation 47초 CPU → **UP 커널(1 vCPU)에서 소프트웨어 렌더링이 CPU 를 다 먹어 zygote 가 굶음**.
- 대응: (1) SMP 커널 빌드(`kernel/build.sh smp`, 여러 wasm 인스턴스=여러 CPU, MEMCG/CPUSETS 등 cgroup 도 추가됨),
  (2) bootanimation 끄기(`debug.sf.nobootanimation=1`), (3) weston 출력 해상도 축소(360x640).

## 9. SMP 커널로 Android 부팅 성공
- `JOBS=6 kernel/build.sh smp` (약 2분) → bundle 에 SMP 패치 포함(12.5 MiB). SMP .config 에도 binder 3옵션 유지.
- s12: `node js/cli.ts --cpus 4 --mem 3072 ...`, bootanimation 끔, weston 360x640.
  - t=60s: system_server, com.android.systemui, permissioncontroller, phone 실행
  - **t=120s: `getprop sys.boot_completed` = 1**, com.android.launcher3 실행 (세션 시작부터 약 2분)
  - t=180s: Container FROZEN (waydroid suspend_action=freeze; 화면 꺼짐 → 컨테이너 동결). 메모리 free 24MB / cache 2.3GB.
- 결론: UP(1 CPU)에서는 소프트웨어 렌더 때문에 zygote 가 굶어 부팅 불가, SMP 4 CPU 에서는 2분 안에 부팅.

## 10. 요구 변경: 브라우저에서 바로 안드로이드 (코디네이터 지시 반영)
목표: 127.0.0.1:8793 을 열면 데비안 부팅 → waydroid 자동 시작 → 안드로이드 화면이 브라우저에.

### 10a. "waydroid" 배포 이미지 (erofs) 를 따로 구움
- VM(arm64 Ubuntu)에서 `debian.tar`(이미지 빌드 산출물, 소유권 보존) 를 `~/wdroot` 에 풀고 **네이티브 chroot** 로 설치:
  repo.waydro.id(trixie) + `waydroid weston socat kmod`, iptables-nft 대안, waydroid-net.sh 패치(iptables-nft, 규칙마다 `|| true`),
  `hardware_manager.py` 패치(`suspend_action = none` 이면 동결 안 함), lxc/lxc-net 자동시작 끔.
- Android 이미지(arm64_only system.img 1.63GB + vendor.img 236MB) 를 `/usr/share/waydroid-extra/images` 에 (waydroid 가 init 때 미리 설치된 이미지로 인식).
- scrcpy-server v5.0.1 → `/usr/share/kw-waydroid/scrcpy-server.jar`; OMX 를 뺀 vendor VINTF manifest → `/usr/share/kw-waydroid/overlay/...`.
- 자동 시작: `/etc/init.d/kw-waydroid` (S02) → `/usr/local/sbin/kw-waydroid-start` (소스: `waydroid-exp/rootfs/`).
  상태는 data 디스크(`/data/waydroid/{varlib,udata}`, ext4)에 bind mount, 첫 부팅 때 `waydroid init`.
- `mkfs.erofs --tar=f -L kwroot` (무압축, 2.5GB) → `vendor/build/distro/waydroid.erofs` + `waydroid.id`, `guest/build.sh index` 로 distros.json 에 추가.
- 웹: `web/index.html` 에 기본 파라미터 리다이렉트(`?distro=waydroid&cpus=4&mem=3072`), `web/public/android-mirror.js`(scrcpy 플레이어, `?android=scrcpy` 일 때만).

### 10b. scrcpy 경로 (코디네이터가 정한 화면 방식) — 막힘
채널: 페이지 `KW.vm.connect(27183)` → 게스트 127.0.0.1:27183 (kwtty/vsock) → `socat ... EXEC:"nsenter -t <android init pid> -n socat STDIO ABSTRACT-CONNECT:scrcpy"` → Android 의 abstract 소켓 `@scrcpy`.
CLI 에서는 `--forward 27183:27183` + `waydroid-exp/scrcpy-probe.mjs` 로 검증. adb 불필요. 채널 자체는 동작(더미 바이트 0x00, device meta, codec "h264" 수신까지 확인).
막힌 지점(순서대로):
1. `waydroid suspend_action=freeze`: 화면 꺼지면 컨테이너 FROZEN → 모든 lxc-attach/scrcpy 정지. → `suspend_action = none` 패치 + `svc power stayon true`.
2. MediaCodec 생성이 영원히 멈춤: `BpMediaPlayerService::getCodecList` → `OmxInfoBuilder` 가 `IOmxStore` 를 기다림
   (vendor VINTF 에 IOmxStore 선언, 서비스 바이너리 없음: `Could not find 'android.hardware.media.omx@1.0::IOmxStore/default' for ctl.interface_start`).
   → overlay manifest 에서 omx hal 제거 → 멈춤 해소.
3. `Failed to initialize video/avc, error 0xfffffffe (NAME_NOT_FOUND)`, 인코더 목록 비어 있음: waydroid 가 `debug.stagefright.ccodec=0` (Codec2 끔).
   → `setprop debug.stagefright.ccodec 1` + mediaserver 재시작 → `Using video encoder: 'c2.android.avc.encoder'`.
4. 입력 surface:
   - c2inputsurface=0(기본): `SIGSEGV null pointer dereference` in `CCodec::createInputSurface()` (OMX GraphicBufferSource 없음)
   - c2inputsurface=1: media.swcodec 가 `std::__throw_bad_weak_ptr` in `Component::asInputSink()` 로 abort → `CodecException 0x80000000`
   - c2inputsurface=-1: `IllegalStateException` at `MediaCodec.dequeueOutputBuffer`
   → **Waydroid 의 소프트웨어 Codec2 로는 surface 입력 H.264 인코딩이 안 됨** (scrcpy 는 surface 입력만 씀). 실측 fps: 0.
   다음 시도 후보: scrcpy 대신 SurfaceFlinger 스크린샷(`screencap`) 기반 MJPEG/RAW 스트림, 또는 게스트(데비안)에서 Wayland 버퍼를 직접 인코딩.

### 10c. 페이지 Wayland 데스크톱(wland) 경로 — 브라우저에 안드로이드 화면 표시 성공
- 페이지는 SMP 커널+`kw.wayland=1`+kwshm 으로 부팅, 게스트 rc 가 wland 릴레이(`/usr/lib/kw/wlandr`)를 `/run/user/1000/wayland-0` 에 띄움.
  kw-waydroid-start 가 `kw.wayland=1` 을 보면 weston 대신 이 소켓을 waydroid session 에 넘김 → Android hwcomposer 가 페이지 컴포지터에 직접 연결
  (`WAYLAND_DISPLAY: wayland-0`, `Waydroid hwcomposer services are ready`, wlandr: `app conn 1 attached`). 인코딩 없음(kwshm 공유 메모리).
- 창은 `waydroid show-full-ui` 를 **세션과 같은 D-Bus 세션 버스**로 실행해야 뜸 (안 그러면 `Unable to autolaunch a dbus-daemon without a $DISPLAY`).
- ego-browser 실측(2026-12-01, http://127.0.0.1:8793/?distro=waydroid&cpus=4&mem=3072):
  페이지 부팅 1.73s(4 CPU) → 커널 21s 에 system.img loop mount → **sys.boot_completed=1 약 543s(9분)** →
  show-full-ui 10초 만에 페이지에 "Waydroid" 창(최대화) → **Android 상태바(시계 3:04, 배터리), 내비게이션 바가 브라우저에 그려짐** (스크린샷 확인).
  이후 화면이 다시 검게 됨: SystemUI 크래시 반복 추정 (`FileProvider: Failed to resolve canonical path for /storage/emulated/0/. ... IOException: Connection refused` — FUSE /storage/emulated).
- 브라우저 부팅이 CLI(70s)보다 훨씬 느린 이유 추정: Android 디스플레이가 페이지 크기(약 1806x790)로 잡혀 surfaceflinger 소프트웨어 렌더(swiftshader)가 CPU 를 독점 (top: surfaceflinger 105%, 5분40초).

### 10d. 대안 검토: Android 를 PID1 로 직접 부팅 (데비안·LXC 없이)
근거(.agents/kernel/devices.md 등):
1. 디스플레이 장치: `kwfb`(/dev/fb0, XRGB8888, mmap, 페이지가 커널이 yield 할 때 최대 ~50Hz 로 읽음, vsync 없음, 한 번에 한 프로그램),
   `virtio-gpu` DRM(/dev/dri/card0 KMS dumb buffer + renderD128, 페이지 WebGL2 로 virgl 3D 가능), 그리고 kwshm(+wland Wayland).
2. 그래픽 연결: Android 13 은 fbdev HWC 가 없음. 현실적인 길은 drm_hwcomposer + minigbm/gbm_gralloc(KMS dumb buffer) + swiftshader/virgl,
   즉 Waydroid 대신 "Android-x86/cuttlefish 계열 vendor" 를 aarch64 용으로 새로 빌드해야 함. Waydroid vendor 는 Wayland hwcomposer 전용.
3. 입력: kwinput(event0 키보드, event1 마우스, event2 태블릿)은 디스플레이가 있을 때만 생김 → Android InputReader 가 evdev 로 읽을 수 있음(IDC 파일 필요).
4. 그 밖에: binderfs 마운트, ueventd/vold/fstab, first-stage init, SELinux 끔(커널에 SELinux 없음) 등 init 을 직접 맞춰야 함.
결론: 이번 실험에서 Waydroid 경로가 이미 부팅·화면 표시까지 됐으므로, PID1 직행은 vendor(HAL) 를 새로 만들어야 하는 큰 작업이라 보류.
(Waydroid 이미지 그대로 PID1 로 띄우면 hwcomposer 가 Wayland 를 요구하므로 결국 컴포지터가 필요함.)

## 11. 로컬 서버
- Mac: `cd ~/repos/unkernel-waydroid && PORT=8793 HOST=127.0.0.1 nohup node serve/.output/server/index.mjs > serve/server.log 2>&1 &`
- `http://127.0.0.1:8793/` → `?distro=waydroid&cpus=4&mem=3072` 로 리다이렉트 (index.html). 다른 배포판은 `?distro=debian` 등.
- 재빌드 절차: VM(`limactl start ukw`) → `~/wdroot` 수정 → mkfs.erofs → `guest/build.sh index` → `pnpm --filter unkernel-web build` → `limactl copy -r ukw:/home/home.guest/unkernel/web/.output serve/` → 서버 재시작.
- 자원: VM 은 쓰지 않을 때 `limactl stop ukw` (8GB RAM 반환). `~/.lima` 24GB, `serve/` 2.6GB.

## 12. "Android PID1 직행" 실현가능성 심화 조사 (코디네이터 요청)
질문: 데비안·LXC 없이 Android 유저스페이스를 wasm 커널의 PID1 로 직접 띄울 수 있나? vendor(HAL)를 aarch64+virtio-gpu(drm_hwcomposer)로 새로 빌드하는 경로의 난이도·필요 소스·공수.

### 왜 Waydroid vendor 를 그대로 PID1 로 못 쓰나
- Waydroid 의 `vendor.img`(MAINLINE)는 **Wayland hwcomposer**(`hwcomposer.drm_minigbm`/`libdrm_waydroid` 아님, `android.hardware.graphics.composer` 가 libwayland 클라이언트로 동작)를 씀. 로그 확인: `hwcomposer: WAYLAND_DISPLAY: wayland-0`, `eglInitialize ... eglCreatePbufferSurface: EGL_SUCCESS`. 즉 vendor HAL 자체가 "밖에 Wayland 컴포지터가 있다"를 전제. 그래서 LXC 를 걷어내도 결국 컴포지터(weston 또는 페이지 wland)가 필요 — "직행"의 이점이 사라짐.
- 게다가 Android init(first-stage)은 보통 SELinux(정책 로드), `/system`·`/vendor` 마운트, uevent, fstab(super 파티션/dm-verity) 를 요구. unkernel 커널엔 SELinux·dm-verity·device-mapper 없음(= Permissive 로도 못 감, `/sys/fs/selinux` 없음). Waydroid 가 LXC 로 감싸는 이유가 바로 이 호스트 커널 비호환 흡수(binderfs 네임스페이스, cgroup, 네트워크, fstab 생략, init 환경변수 주입).

### PID1 로 가려면 바꿔야 할 것 (난이도 순)
1. **그래픽 vendor 교체**: Wayland HWC → **drm_hwcomposer + minigbm(gbm_gralloc)** 를 virtio-gpu(`/dev/dri/card0`, KMS dumb buffer)에 붙이는 vendor 를 새로 빌드.
   - 소스: AOSP `external/drm_hwcomposer`, `external/minigbm`(gbm backend), Mesa(virgl/llvmpipe) 또는 SwiftShader(Vulkan). virtio-gpu KMS + dumb buffer 는 unkernel 이 제공(devices.md).
   - 난관: unkernel virtio-gpu 는 ACCESS_PLATFORM 없음·간단 모델. gralloc 이 필요로 하는 buffer import/export(gbm BO → DRM prime fd)가 이 DRM 드라이버에서 되는지 미검증. renderD128(virgl) 3D 는 페이지 WebGL2 필요.
2. **Android 플랫폼을 aarch64 로 새로 빌드**: Android-x86/cuttlefish 의 보드 설정을 arm64+virtio 로 포팅. cuttlefish(`device/google/cuttlefish`)는 이미 virtio-gpu/drm_hwcomposer/gralloc_minigbm 를 쓰는 **유일한 공식 레퍼런스**지만 crosvm VMM 전제(vsock, virtio-input, virtio-console, goldfish/ranchu HAL 일부). unkernel 에 없는 virtio-input·virtio-console 을 kwinput/kwtty 로 대체하거나 HAL 패치 필요.
   - 소스 규모: AOSP 전체 체크아웃(~250GB, repo sync 수 시간) + `lunch aosp_cf_arm64_...` 빌드(머신 따라 2~8시간). 커널 설정(binder, ashmem/memfd, virtio-gpu, vsock)은 이미 확보.
3. **init/fstab/SELinux**: first-stage init 을 ramdisk 로 바꾸고 SELinux 끄기(androidboot.selinux=permissive 로는 부족; 커널에 selinuxfs 없으면 init 이 `/sys/fs/selinux` 없을 때 enforcing 요구 안 하도록 빌드 플래그 `ALLOW_PERMISSIVE_SELINUX`/`BUILD_BROKEN_...`). super.img(dynamic partitions) 대신 raw system/vendor 마운트.
4. **입력**: kwinput(evdev event0/1/2)을 Android InputReader 가 읽게 IDC/키레이아웃 추가. (디스플레이가 있을 때만 kwinput 장치가 생기므로 virtio-gpu KMS 가 먼저 떠야 함.)

### 공수·현실성 결론
- **이번 실험 범위에선 비현실적.** 최소 PoC(부팅 로그)조차 AOSP arm64 cuttlefish 트리 체크아웃+커스텀 보드+vendor 빌드가 선행돼야 하고(디스크 250GB+, 빌드 수 시간, 이 Mac 의 16GB RAM/60GB 디스크론 lima VM 안에서 불가), drm_hwcomposer↔unkernel virtio-gpu 호환은 코드를 고쳐가며 맞춰야 하는 미지수. 보수적으로 **엔지니어 수 주(2~6주) 작업**.
- 반면 **Waydroid(LXC) 경로는 이미 wasm 커널 위에서 Android 13 유저스페이스 부팅 + 브라우저 탭에 SystemUI 표시까지 달성**(섹션 9·10). "직행"이 주는 이점(LXC 오버헤드 제거)은 작고, 잃는 것(검증된 Waydroid 자동화·이미지)은 큼.
- **권장**: PID1 직행은 보류. 대신 (a) Waydroid 경로의 부팅 속도/렌더 최적화(디스플레이 축소=완료, GPU 가속=페이지 WebGL2+virgl 로 surfaceflinger GPU 렌더 시도), (b) scrcpy 인코더 대안(아래)로 미러 fps 확보가 투자 대비 효율이 높음.

## 13. scrcpy → ws-scrcpy 미러 현황 (요약)
- **채널(게스트↔페이지)**: 완성. 페이지 `KW.vm.connect(27183)`(kwtty/vsock) → 게스트 `socat TCP-LISTEN:27183 → nsenter -n socat ABSTRACT-CONNECT:@scrcpy`. adb 불필요(scrcpy 를 `app_process` 로 직접 실행, forward tunnel). 핸드셰이크(dummy byte, device meta, codec id "h264")까지 수신 확인. 플레이어는 `waydroid-exp/android-mirror.js`(ws-scrcpy 프로토콜 호환, WebCodecs H.264 디코드, 터치/키 제어 메시지) — `?android=scrcpy` 로 자동 시작.
- **막힌 곳**: Waydroid 소프트웨어 Android(Codec2 sw) 에 **surface-input H.264 인코더가 사실상 없음**. scrcpy 는 MediaCodec surface 입력 전용인데 `c2.android.avc.encoder` 의 `createInputSurface` 가 (OMX GraphicBufferSource 부재로) segfault/bad_weak_ptr/IllegalState 중 하나로 실패. 실측 미러 fps=0.
- **대안(미착수)**: (1) scrcpy 를 buffer-input 로 패치 + SurfaceFlinger `screencap`/가상 디스플레이 ImageReader 로 프레임을 떠서 소프트 인코딩, (2) 아예 인코딩 없이 wland(Wayland) 경로 사용 — 이미 브라우저에 Android 화면 표시 성공(섹션 10c). 60fps H.264 목표는 소프트 인코더로는 비현실적일 수 있음.

## 14. 자동시작 이미지 재배포 + 공개 URL 검증 (2026-12-02)
- `waydroid init` 이 `-i` 없이 OTA 다운로드(733MB)를 시도하던 버그 수정 → `waydroid init -i /usr/share/waydroid-extra/images` (구워 둔 이미지 오프라인 사용). erofs 재빌드(waydroid-27fb9f23), web 재빌드, `serve/.output` 재배포 완료. 로컬·ngrok 200.
  → 사용자들이 보던 'Reading the waydroid image failed: I/O errors' 는 재빌드 중 파일 교체 때문이었고, 재배포로 해소.
- 검증:
  - **로컬(127.0.0.1:8793, 영속 OPFS 디스크)**: 자동으로 부팅→session→**약 510s 에 페이지 Wayland 데스크톱에 폰 모양 창("Phone is starting…", 432×768) 자동 표시** (스크린샷 `waydroid-exp/android-phone-booting-in-browser.png`), SystemUI 상태바도 확인(`android-systemui-in-browser.png`). show-full-ui 수동 단계 불필요.
  - **공개 ngrok(ego-lite 크롬, `?data=0` 로 fresh)**: 부팅·init-i·container·session 시작까지 정상, Android 유저스페이스 뜸. 그러나 ~12분에도 안정적 창 못 봄 — `binder: release 534:728 transaction still active` + 앞서 본 **SystemUI `/storage/emulated/0` FileProvider 크래시(Connection refused)** 루프로 boot_completed=1 지연. 메모리는 여유(~2680MB free).
- 정리: 자동시작 자체는 동작(로컬 영속 디스크서 창 자동 표시 확인). 남은 신뢰성 이슈 = (a) 8~9분 소프트 부팅, (b) SystemUI /storage 크래시 루프. 둘 다 아래 스냅샷 복원으로 우회 가능.

## 15. 스냅샷 복원으로 "열면 바로 폰" (99 아이디어) — 실현가능성
unkernel 은 **전체 머신 스냅샷/복원** 지원 (js/core/snapshot.ts, .agents/js.md):
- `KernelInstance.snapshot({stop})` → `KernelSnapshot` = 게스트 **전체 메모리** + 각 디스크 상태 + 디바이스 상태 + CPU 수 + linux_banner(지문). `encodeSnapshot`/`decodeSnapshot`, CLI `--restore FILE` 로 부팅 대신 복원.
- **메모리 크기**: 설정 메모리 전체(여기 3072 MiB)이나 free 페이지는 0으로 남음(`freeBytes`) → gzip/zstd 로 매우 잘 압축(부팅 후 실사용 RSS ~700MB 수준). 압축 후 대략 수백 MB 예상.
- **디스크는 스냅샷에 안 담김**(data-disk.md): 스냅샷은 디스크를 uid+gen 로 "참조"만 하고, 복원 시 identity 가 다르면 ext4 손상 방지를 위해 거부. 따라서 **부팅된 상태의 data 디스크 이미지도 같이 배포**해야 하고 uid/gen 이 정확히 일치해야 함.
- **복원 조건**: 같은 커널(banner)·같은 디바이스 구성·호환 CPU 수. `/data` 가 commit=1·1s dirty expiry 라 실행 중 스냅샷은 수 초 내 복원불가가 되므로, 베이킹은 `snapshot({stop:true})`(CLI `--snapshot`/suspend)로 머신을 멈춰 디스크를 봉인해서 떠야 함.
- **GL 블로커(gl.md:792)**: virtio-gpu **3D 리소스/컨텍스트가 살아있는 동안 스냅샷 거부**. 우리 Waydroid 는 surfaceflinger 가 swiftshader(소프트)이고 화면은 wland+kwshm(외부버퍼)라 virtio-gpu 3D 컨텍스트를 안 잡을 가능성 높음(→ 스냅샷 허용 기대). `?gl=1`(virgl)면 거부될 수 있음. **검증 필요.**
- **웹 복원 경로 부재**: 페이지는 OPFS/IndexedDB 에 "로컬로 suspend 된 세션"만 resume(session.ts). **서버가 배포한 스냅샷을 받아 복원하는 흐름은 없음** → 페이지에 코드 추가 필요(예: `?restore=<url>` → fetch blob → decodeSnapshot → 배포된 data 디스크(일치 uid/gen) 붙여 createKernelOn 복원). CLI 는 이미 `--restore` 지원.

### 결론·공수
- **유망. 1순위 UX 개선으로 추천.** 필요한 작업: (1) 오프라인 베이크 파이프라인(CLI 로 Android 부팅→boot_completed→`node js/cli.ts ... --data disk.img` 실행 후 suspend 로 `out.kwsnap`+봉인된 disk.img 생성), (2) 스냅샷+디스크를 serve 에 배포, (3) 페이지에 `?restore=<url>` 복원 코드 추가, (4) GL 3D 블로커 회피(소프트 렌더로 스냅샷) 확인. 예상: 엔지니어 수일.
- **용량/시간(추정)**: 스냅샷 수백 MB(압축) + data 디스크 수백 MB → 다운로드 수십 초~2분 + 복원 수 초. 8~9분 콜드부팅 대비 큰 개선이고 SystemUI 크래시 루프도 "이미 뜬 상태"를 복원하므로 회피.
- **차선(스냅샷 전, 즉시 가능한 부팅 단축)**: 해상도 더↓(이미 432×768), 안드로이드 서비스 더 끄기(bootanim 끔 완료; 추가로 불필요 HAL/앱), zygote preload 축소, `--cpus 6`.

## 16. 키오스크 풀스크린 UX ("폰만 뜨게")
현재: 페이지 Wayland 데스크톱(topbar+Dock+월페이퍼) 위에 Android 가 '창'. 목표: 데비안/데스크톱 숨기고 폰 화면만 전체화면 + 부팅 중 "폰 켜지는 중" 스플래시.
- 구현 위치(페이지, web/src): `?kiosk=1` 같은 플래그로 (a) topbar/Dock/월페이퍼/런처 숨김(CSS, store.ts/ui.ts), (b) 단일 wayland toplevel 을 자동 포커스+최대화/풀스크린(wm.ts, wayland/host.ts), (c) wayland 창이 뜨기 전까지 "Phone is starting…" 오버레이(index.html 부트스트랩에 추가, 창 map 되면 제거).
- 서버 쪽은 이미 `?distro=waydroid` 자동 리다이렉트 → 여기에 `&kiosk=1` 추가하면 됨. 코드 변경은 web/ 소스 수정+재빌드 필요(이번 턴엔 미착수, 다음 단계).
- PID1 직행이 되면 데비안 레이어가 없어 이 목표에 더 부합하나(섹션 12), 공수가 커서 스냅샷+키오스크 조합이 현실적 1순위.
