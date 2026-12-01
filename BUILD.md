# BUILD — 다른 머신에서 처음부터

> unkernel 자체는 이 레포에 복사하지 않는다. 업스트림을 클론하고, 이 레포의 `patches/`·`image/` 를 적용한다.

## 0. 호스트 요구사항

unkernel 빌드는 **리눅스 호스트 전용**이다 (`setup.sh` 가 ELF 도구를 검사, binaryen 은 x86_64/aarch64-linux 릴리스). macOS 라면 리눅스 VM 안에서 빌드한다.

- zig 0.16, node ≥ 24 (JSPI), clang ≥ 21 (wasm64), lld 22 (패치본, 소스 빌드), cmake ninja gcc flex bison bc m4 e2fsprogs meson, pnpm
- 디스크: unkernel + 이미지 빌드에 넉넉히 (VM 기준 100GB 권장). RAM 12GB+.

### macOS 에서 쓴 방법 (참고)

```sh
brew install lima        # 의존성 없음, sudo 없음, Virtualization.framework
limactl create --name=ukw --cpus=8 --memory=12 --disk=100 --vm-type=vz --mount-none template:ubuntu-24.04
limactl start ukw
# VM 안에서: apt.llvm.org clang-22/lld-22/llvm-22, zig 0.16, node 26, pnpm 설치
```

> macOS APFS 는 대소문자 구분이 없어 리눅스 소스 트리에 부적합하다. 반드시 VM(ext4) 안에 클론한다.

## 1. unkernel 클론 + 툴체인

```sh
git clone https://github.com/pithings/unkernel ~/unkernel
cd ~/unkernel
./setup.sh --check              # All prerequisites found 확인
kernel/build.sh toolchain       # 패치한 lld22 소스 빌드 (오래 걸림)
```

## 2. binder 커널 설정 적용

`arch/wasm/configs/kw_defconfig` 에 binder 3옵션을 넣는다. 이 레포의 패치를 적용:

```sh
cd ~/unkernel
git apply /path/to/undroid/patches/binder-kw_defconfig.patch
# 또는 수동으로 kw_defconfig 에 추가:
#   CONFIG_ANDROID_BINDER_IPC=y
#   CONFIG_ANDROID_BINDERFS=y
#   CONFIG_ANDROID_BINDER_DEVICES="binder,hwbinder,vndbinder"
```

binder 는 `MMU && NET` 만 의존하고 Linux 7.3 엔 `CONFIG_ANDROID` 게이트가 없다. `binder_alloc` 가 `vmap` 을 안 써서 `VMALLOC_FLAT` 제약에 안 걸리므로 **패치 없이 컴파일·링크된다**.

### (선택) binder 동작 검증

`image/bindertest.c` 를 aarch64 정적으로 빌드(`zig cc -target aarch64-linux-musl`)해 게스트에서 실행하면 `/dev/binderfs/{binder,hwbinder}` 에서 ping→pong(protocol v8) `PASS` 가 나온다.

## 3. SMP 커널 빌드 (필수)

```sh
JOBS=6 kernel/build.sh smp       # SMP .config 에도 binder 3옵션 유지됨
```

UP(1 CPU)에서는 소프트웨어 렌더로 zygote 가 굶어 **안드로이드 부팅이 안 된다**. 반드시 SMP.

## 4. Waydroid 배포 이미지(erofs) 굽기

VM(arm64) 안에서 `debian.tar` 를 `~/wdroot` 에 풀고 **네이티브 chroot** 로 설치한다:

- `repo.waydro.id`(trixie) 에서 `waydroid weston socat kmod`
- iptables 를 nft 대안으로, `waydroid-net.sh` 패치(iptables-nft, 규칙마다 `|| true`)
- `hardware_manager.py` 패치: `suspend_action = none` 이면 컨테이너 동결 안 함
- lxc / lxc-net 자동시작 끔
- Android 이미지(arm64_only `system.img` 1.63GB + `vendor.img` 236MB)를 `/usr/share/waydroid-extra/images` 에 미리 둠 → `waydroid init -i`(오프라인, 733MB 다운로드 안 함)
- vendor VINTF manifest 에서 **OMX HAL 제거**(IOmxStore 선언만 있고 서비스 없음 → MediaCodec 무한 대기 방지)
- 자동시작: `image/kw-waydroid.init` → `/etc/init.d/kw-waydroid` (S02), `image/kw-waydroid-start` → `/usr/local/sbin/kw-waydroid-start`

```sh
mkfs.erofs --tar=f -L kwroot ... waydroid.erofs   # 무압축 ~2.5GB
# vendor/build/distro/ 에 waydroid.erofs + waydroid.id
guest/build.sh index                               # distros.json 에 추가
```

## 5. 웹 빌드 + 서버

```sh
pnpm --filter unkernel-web build                   # web/.output
# web/index.html: 기본 리다이렉트 ?distro=waydroid&cpus=4&mem=3072
PORT=8793 HOST=127.0.0.1 node serve/.output/server/index.mjs
```

`http://127.0.0.1:8793/?distro=waydroid&cpus=4&mem=3072` 를 **크롬 데스크톱**(crossOriginIsolated + SMP 4 CPU)으로 연다. 데비안 부팅 → waydroid 자동시작 → 약 8~9분 뒤 안드로이드 full-ui 창.

### 자동시작의 핵심

`waydroid show-full-ui` 는 세션과 **같은 D-Bus 세션 버스**로 실행해야 창이 뜬다. 안 그러면 `Unable to autolaunch a dbus-daemon without a $DISPLAY`. `kw-waydroid-start` 가 `kw.wayland=1` 이면 weston 대신 페이지 Wayland 소켓(wland)을 session 에 넘겨, Android hwcomposer 가 페이지 컴포지터에 **인코딩 없이** 직접 연결한다.

## 알려진 이슈

- **콜드 부팅 ~8분**: 소프트웨어 렌더(swiftshader)가 CPU 독점. → 스냅샷 복원(로드맵) 으로 해결 예정.
- **공개 첫 방문 불안정**: fresh state 로 ngrok 열면 `boot_completed` 부근에서 SystemUI `/storage/emulated` FileProvider 크래시 루프가 가끔. 영속 상태로는 안정.
- **모바일 불가**: 폰 브라우저는 CPU 2코어 제한이라 안드로이드 부팅 안 됨. PC 크롬만.

전체 기록: [docs/experiment-log.md](docs/experiment-log.md).
