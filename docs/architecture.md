# unkernel 아키텍처 분석

분석 대상: `/Users/home/repos/unkernel-waydroid` (작업용 실험 파일
`EXPERIMENT.md`, `serve/`, `waydroid-exp/` 는 제외). 근거는 README.md,
AGENTS.md, `.agents/*.md`, `docs/`, `kernel/`, `guest/`, `js/`, `web/`,
`gl/`, `vk/`, `va/` 의 문서와 코드다. 각 주장 옆에 근거 파일을 적었고,
문서에서 확인하지 못한 부분은 "확인 못 함" 으로 따로 표시했다.

## 1. 한 줄 요약과 전체 구성도

### 한 줄 요약

Linux 7.3.4 커널을 통째로 wasm 모듈 하나(`unkernel.wasm`)로 컴파일하고,
유저 프로그램(수정하지 않은 aarch64 ELF)만 커널 안에 링크된 Zig 소프트웨어
CPU(kwemu)로 에뮬레이트해서, 브라우저 탭이나 Node 에서 진짜 MMU 가 있는
Linux 를 돌리는 프로젝트다 (README.md, AGENTS.md).

- 커널(시스템콜, 스케줄러, mm, ext4, TCP/IP)은 에뮬레이트가 아니라
  네이티브 wasm 코드로 돈다.
- 유저 공간만 에뮬레이트한다. kwemu 는 커널의 페이지 테이블을 직접
  걷는다 (README.md "How it works").
- 장치는 JS 호스트와 이야기하는 작은 반가상화 드라이버(kwblk, kwnet,
  kwfb ...)다.

### 전체 구성도 (브라우저, 워커 모드 기준)

```text
+-------------------- 브라우저 탭 (COOP/COEP) -------------------+
| 메인 스레드 (web/src, React 데스크톱)                          |
|  - wterm 터미널, 창, 캔버스 표시, 키/마우스 -> evdev           |
|  - WebGL2: virglrenderer.wasm (게스트 GL)                      |
|  - WebGPU: kwvk 렌더러 + naga.wasm (게스트 Vulkan)             |
|  - WebCodecs: kwva (게스트 VA-API), Web Audio                  |
|  - vsock 호스트(GL/VK/VA 링크), 커널 모듈 컴파일               |
|        |  postMessage + SharedArrayBuffer 링(입력/프레임)      |
|        v                                                       |
| Web Worker: 커널 워커 (= CPU 0, 모든 장치 import 담당)         |
|  +-----------------------------------------------------------+ |
|  | unkernel.wasm  (vmlinux32.wasm + base.cpio + SMP 패치)    | |
|  |  Linux 7.3.4 arch/wasm  <->  kwemu (aarch64 CPU, Zig)     | |
|  |   - syscalls/sched/mm/ext4/overlayfs/TCP-IP  (native)     | |
|  |   - kwemu: 인터프리터 -> decoded-op -> wasm JIT           | |
|  |  게스트 유저공간: Alpine/Debian aarch64 바이너리          | |
|  +-----------------------------------------------------------+ |
|   | JSPI(wasm_switch_to)   | 장치 import / IRQ 비트            |
|   v                        v                                   |
|  js/core: Kernel, NetStack(TCP/IP in JS), block, jit host      |
|   |            |                       |                       |
|   |  중첩 Web Worker: CPU 1..N (SMP, 공유 메모리)              |
+---|------------|-----------------------|-----------------------+
    |            |                       |
    v            v                       v
 [디스크]       [네트워크]               [JIT 모듈]
 erofs 루트     Wisp (WebSocket)         WebAssembly.Module
  (HTTP Range)   wss://wisp...            -> 함수 테이블 슬롯
 ext4 데이터    fetchRoutes
  (OPFS/IDB)     (CORS 미러)
```

근거: web.md "Worker mode"/"Several CPUs", js.md "Worker mode",
"CPU threads", gl.md (렌더러는 "the page's thread either way"),
kernel.md "Host interface".

## 2. 커널: arch/wasm 포팅

### 2.1 출처와 패치 구성

- 베이스는 kernel.org Linux v7.3.4 (`7595a62d45e`), 그 위에
  `kernel/patches/linux/series` 순서로 패치를 `git am` 한다
  (kernel.md "Tree and patch workflow").
- `arch/wasm` 은 Joel Severin 의 linux-wasm 포트에서 출발했고, 아키텍처
  패치의 약 1/4 줄이 그의 코드다 (kernel.md).
- 핵심 패치: `wasm-add-the-Wasm-WebAssembly-architecture.patch`
  (11,360 줄; `arch/wasm/kernel/entry.S`, `traps.c`, `irq.c`,
  `park.c`, `process.c`, `mm/fault.c`, `mm/tlb.c` 등).
- 범용 커널 변경도 있다: `mm-add-VMALLOC_FLAT...`,
  `sched-let-an-arch-hold-tasks-on-their-CPU...`,
  `kthread-add-park-points...`, `sched-let-an-arch-poll-its-pending-
  interrupts-in-con...` 등.
- 장치 드라이버는 각각 별도 패치: `wasm-kwblk-*`, `wasm-kwnet-*`,
  `wasm-kwfb-*`, `wasm-kwsnd-*`, `wasm-kwvirtio-*`, `wasm-kwusb-*` 등.

### 2.2 빌드와 툴체인

| 단계 | 내용 (kernel/README.md, toolchain.md) |
| --- | --- |
| 컴파일러 | 시스템 clang 21+ (22 검증), Zig 0.16 (kwemu) |
| 링커 | LLVM 22.1.8 의 `wasm-ld` 를 패치해서 직접 빌드 |
| lld 패치 | GNU ld 식 링커 스크립트 + weak 시그니처 수정 (Joel 것을 LLVM 18 에서 포팅), 비공유 메모리용 수정 2개 (`kernel/patches/llvm/0001~0003`) |
| Kbuild 래퍼 | `kernel/tools/fake-llvm/llvm-wrapper.py` |
| 산출물 | `vmlinux` (memory64 + table64) |
| lowering | Binaryen 133 `wasm-opt --memory64-lowering --table64-lowering -O2` -> `vmlinux32.wasm` |
| 번들 | `bundle.mjs`: vmlinux32 + `base.cpio` + cmdline + 데이터 디스크 템플릿 + UP->SMP 패치(약 2 MiB)를 커스텀 섹션에 |

- LLVM 18 이 아닌 22 를 쓰는 이유: clang 20+ 와 Zig 이 wasm64 에서
  table64 `call_indirect` 를 내는데 LLVM 18 wasm-ld 는 잘못된 모듈을
  만든다 (toolchain.md).
- 32비트 lowering 은 RAM 이 4 GiB 미만이라 정확하다. V8 에선 속도 동일,
  JavaScriptCore 에선 약 20% 빠르고, memory64 가 없는 Safari 에서도
  돈다 (kernel.md "Two builds", web.md "Engines").
- 빌드는 재현 가능하다(같은 트리 -> 같은 바이트). 첫 빌드 약 12분,
  대부분 wasm-ld 빌드 (README.md "Building from source").

### 2.3 메모리 모델 (MMU 흉내)

- 커널은 direct map 에서만 돈다: 가상 = 물리 = 선형 주소,
  `phys_base` = 0, 게스트 RAM 은 4 GiB 미만 (kernel.md "Memory model").
- 유저 페이지 테이블은 게스트 ISA 와 무관하게 RISC-V Sv48 형식, 4단계.
  kwemu 가 하드웨어처럼 걷는다. TASK_SIZE 는 1<<48.
- kwemu 는 PTE 를 쓰지 않는다. A=0 이거나 store 시 D=0 이면
  `KW_EV_FAULT` 를 올리고 커널이 비트를 세팅하거나 `handle_mm_fault`.
- kwemu 내부 TLB: 읽기/쓰기 각각 1024 엔트리 direct-mapped, 접근당
  비교 1번 (kwemu.md "Interpreter machinery").
- `copy_{to,from}_user` 등 uaccess 는 소프트웨어로 페이지 테이블을
  걸어서 fault-in 한다 (`arch/wasm/mm/fault.c`).
- vmalloc 제약: `mm/vmalloc-flat.c` (`CONFIG_VMALLOC_FLAT`) 는
  direct-map 메모리를 돌려주므로 흩어진 페이지의 `vmap()` 은 NULL.
  `VMAP_STACK` 없음, 스택 가드 없음, per-cpu 는 `percpu-km`.
  커널 스택은 16 KiB, 오버플로를 감지하지 못한다.
- 그 결과 fork, COW, mmap, 공유 메모리, 스레드, 시그널이 실기와 같게
  동작한다 (README.md "A real kernel"). NOMMU 포트가 아니다.

### 2.4 인터럽트와 타이머

- IRQ 는 커널 메모리의 `wasm_host_irqs` 비트이고, 호스트가 쓰고 커널이
  폴링한다: console=1, net=2, block=3, sync=4, input=5, vsock=6,
  shm=7, snapshot=8, profile=9, virtio=10 ... bt=14 (kernel.md
  "IRQs and time", `asm/irq.h`).
- kwemu 는 진입 시와 블록 끝마다(최소 64 명령마다) `*irq_pending` 을
  보고 `KW_EV_INTERRUPT` 로 돌아온다.
- 타이머는 호스트 monotonic 시계에 대한 one-shot 데드라인.
- 점검 시점: 슬라이스 끝, `arch_cpu_idle` (`poll_oneoff`),
  `cond_resched()` 128회마다.
- 슬라이스 = 유저 명령 200k 개 (`KW_SLICE`), syscall/fault 마다 1000
  차감 (`KW_ENTRY_COST`), 유저 코드가 바쁘면 20 ms 마다 호스트에 양보
  (`KW_YIELD_NS`) (`arch/wasm/kernel/traps.c`).
- `CNTVCT_EL0` 은 벽시계가 아니라 이 CPU 의 retired 명령 수라서 vDSO 가
  없고 `clock_gettime` 은 진짜 syscall 이다 (kernel.md "kwemu contract").

### 2.5 컨텍스트 스위치 (JSPI)

- 커널 태스크마다 자기 wasm 스택을 가진다. `__switch_to` 가 suspending
  import `wasm_switch_to` 를 부르면 호스트가 현재 스택을 promise 에
  세워 두고 다음 것을 재개하거나, promising export `ret_from_fork` 로
  새 스택을 시작한다 (kernel.md "Tasks: JSPI").
- 그래서 JSPI (`WebAssembly.Suspending`) 가 필수다: Node 24+,
  Chrome/Edge 137+, Firefox 153+, Safari 27+ (docs/index.md).
- 그 밖의 import 는 동기여야 한다. 예: `wasm_driver_block_submit` 은
  blk-mq 원자 컨텍스트에서 불린다.
- JSPI 로 멈춘 스택은 저장할 수 없으므로, 스냅숏은 모든 태스크를
  park 지점으로 모은 뒤 메모리만 저장한다 (kernel.md "Parking",
  `.agents/kernel/parking.md`).

### 2.6 UP vs SMP

| | UP 커널 | SMP 커널 |
| --- | --- | --- |
| 빌드 | `kernel/build.sh kernel` | `kernel/build.sh smp` (`kw_smp.config`, NR_CPUS 16) |
| 메모리 | 비공유 (옵션으로 공유 가능) | `--shared-memory`, wasm atomics |
| 선점 | `ARCH_NO_PREEMPT` | CPU 당 스레드, 같은 방식 |
| 기본 사용 | SDK, CLI | 웹 페이지 (조건 충족 시) |

- SMP 는 CPU 마다 모듈 인스턴스 하나를 각자의 호스트 스레드에서,
  메모리는 하나를 공유한다 (`.agents/kernel/smp.md` "Model").
- JSPI 스택은 그것을 만든 스레드 소유라서, 태스크는 스택을 버릴 수 있는
  지점(유저 모드로 돌아가는 길, kthread restart point)에서만 다른 CPU
  로 옮겨진다 (`ARCH_TASKS_STAY_ON_CPU`).
- 장치 import 는 CPU 0 에서만 응답한다 (kernel.md "SMP").
- 측정: 4 CPU 에서 병렬 작업 약 2.9~3.3배, 8/16 은 이득 적음, CPU 당
  kwemu 상태 9 MiB 를 게스트 RAM 에서 쓴다 (js.md "CPU threads").

### 2.7 시스템콜 진입

- arm64 ABI: x8 = 번호, x0..x5 = 인자, x0 = 결과. 테이블은 arm64 의
  `syscall_64.tbl` (kernel.md "arm64 user ABI").
- 흐름: `user_mode_loop()` 이 `kw_run()` 을 부르고, 게스트가 SVC 를
  만나면 kwemu 가 `KW_EV_SYSCALL` 로 리턴, 커널이 네이티브 wasm 으로
  처리 후 다시 `kw_run()`. 에뮬레이트된 트랩이나 커널 모드가 없다
  (README.md "How it works", `traps.c`).
- 측정(2026-11-14, Node): `getppid` 약 170 ns (네이티브 110,
  qemu-system 1.7 us), fork+exit+wait 약 57~60 us (네이티브 약 70 us).
- 미지원: AArch32 compat, vDSO, SVE, SME, MTE, PAC, BTI, 하드웨어
  watchpoint (kernel.md).

## 3. 유저 공간 실행 (kwemu)

### 3.1 3단 실행 계층

| 계층 | 위치 | 역할 |
| --- | --- | --- |
| 참조 인터프리터 | `src/a64/run.zig` (`runRef`) | 정답 오라클, op 이 없는 명령 처리 |
| decoded-op tier | `src/a64/ops.zig`, `opexec.zig`, `tier.zig` | 블록을 16바이트 op 로 한 번 디코드 후 실행 |
| wasm JIT | `src/emu/jitcore.zig`, `src/a64/jit/*` | 뜨거운 블록을 wasm 모듈로 컴파일 |

- ISA 중립 코어: MMU/TLB/블록 캐시 `src/emu/kwemu.zig`, softfloat
  `src/cpu/fpu.zig` (kwemu.md).
- 커널과의 계약은 `include/kw_emu.h` (`KW_ABI_VERSION` 4). kwemu 는
  할당자도 전역 변수도 없고 상태는 커널이 가진 `struct kw_cpu` 안에
  있다 (`KW_CPU_SIZE` 9 MiB) (kernel.md).

### 3.2 번역 단위

- 블록 = 한 페이지 안의 최대 64 명령 (superblock). 조건 분기는 side
  exit, 같은 페이지 안의 직접 분기는 따라간다. BR/BLR/RET, SVC, 페이지
  경계 등에서 끝난다 (`.agents/a64/tier.md` "Blocks").
- 1 명령 = 1 op 이라 op 인덱스가 곧 retired 명령 수다.
- 블록 테이블: 2-way 32K 블록, 가상 pc 키 (kwemu.md "Lookup").
- JIT 은 디코드된 블록을 wasm 함수 하나로 만들고, 서로 분기하는 뜨거운
  블록 최대 16개를 한 모듈(region)에 묶는다 (kwemu.md "Regions").

### 3.3 wasm 모듈 생성과 설치

- 임계값: 블록이 인터프리터로 2^17 명령을 retire 하면 컴파일
  (kwemu.md "JIT tier").
- 생성 함수 시그니처 `f(x, cpu, irqp, jl) -> i64`. 게스트 레지스터는
  wasm local 에 올리고, load/store 는 데이터 TLB 빠른 경로를 인라인,
  miss 면 그 op 를 인터프리터로 "hand back" 한다.
- 커널이 호스트 import `kw_host_jit_compile(ptr, len, slot, flags)` 를
  부르면 JS 가 `new WebAssembly.Module/Instance` 로 동기 컴파일하고
  커널의 `__indirect_function_table` 에 미리 있는 스텁 슬롯(1024개)에
  설치한다 (`js/core/jit.ts` 머리 주석).
- 슬롯이 차면 clock(second chance) 으로 내쫓는다. 출력은 인터프리터와
  비트 단위로 같아야 한다 (README.md).
- SIMD 가 있는 엔진이면 AdvSIMD, AES, PMULL, SHA 를 v128 로 번역
  (`src/a64/jit/vec.zig`). FP 일부와 LD2-4 등은 인터프리터 호출.
- 엔진 GC 문제: JavaScriptCore/V8 이 해제된 모듈을 늦게 수거해서, 호스트가
  큰 ArrayBuffer 를 할당·분리해 GC 를 유도한다 (`js/core/jit.ts`).

### 3.4 캐시

- 메모리 안 캐시: op arena 448K 슬롯(nursery 320K + tenured ring 128K).
  컴파일된 블록의 op 는 ring 에 보관되어 다음 프로세스가 재사용한다
  (kwemu.md "Cache").
- 자기 수정 코드: 코드 페이지를 필터와 64바이트 비트맵으로 추적해 정확히
  감지 (kwemu.md "Coherence").
- 세션을 넘는 디스크 영속 JIT 캐시는 문서와 `jit.ts` 에서 찾지 못했다.
  스냅숏 복원 시엔 `kw_host_reset` 이 JIT 슬롯과 디코드를 모두 버린다
  (kernel.md). 즉 매 부팅 새로 데운다고 보는 것이 맞아 보인다.

### 3.5 성능 특성

- decoded-op 인터프리터: 정수 코드 약 250~300 M 명령/초 (Node,
  2026-11-17).
- JIT: ash 루프 1.6배, `sort` 2.3배 빨라짐. OpenSSL AES-128-GCM 약
  100 MB/s, SHA-256 약 160 MB/s (README.md).
- 실사용: `apk search` 0.8 s, `apk add python3` 3.4 s. CPU 집약 작업은
  네이티브보다 한참 느리다.
- 짧게 도는 코드(npm 시작 등)는 인터프리터에 머문다. wasm SIMD 없는
  엔진에선 암호 경로도 인터프리터 (README.md "Known limits").
- Safari 는 secure context 가 아닌 `http://` LAN 페이지에서 JS/wasm JIT
  을 끈다: 248 vs 3670 MIPS (web.md "Engines").
- x86 바이너리는 게스트 안의 box64(Debian)/qemu-user(Alpine) 를
  binfmt_misc 로 돌린다. kwemu 에 x86 프런트엔드는 없다 (x64.md).

## 4. 장치

모든 장치는 `wasm_driver_*` import 로 JS 호스트와 통신하는 반가상화
드라이버다. 디스플레이·입력·사운드 등은 지연 생성이라 호스트에 장치가
없으면 등록되지 않는다 (`.agents/kernel/devices.md`).

### 4.1 콘솔/터미널

- `drivers/tty/hvc/hvc_wasm.c`, `console=hvc0`, WASI fd 1/0 으로 입출력.
  크기 변경은 IRQ 1 -> SIGWINCH.
- 페이지 터미널은 wterm. 0번은 hvc0, 1~9번은 `vm.spawn()` 으로 만든 각자
  pty 세션 (web.md "Terminals").
- 게스트 쪽 `kwbox tty serve` (kwtty) 가 vsock 위로 pty 세션을 제공
  (guest/README.md).

### 4.2 블록 디바이스와 저장소

- kwblk: blk-mq 하나, 큐 깊이 32, 디스크 `wda`, `wdb` ... . 제출은
  동기 import, 완료는 IRQ 3 (devices.md "kwblk").
- 루트 구성 (`.agents/data-disk.md`):

```text
/ = overlayfs
    upper : /data/distros/NAME/upper   (ext4 "kwdata", 영속)
    lower : /kw/layer (kw 도구, RAM)
          : /kw/distro (erofs "kwroot", 읽기 전용)
```

- 배포판 이미지: erofs (LZ4/Zstd), 머리에 `KWDISTRO` 헤더가 있어 부팅에
  필요한 앞부분 `prefetch` 를 먼저, 이어서 warm set 을 HTTP Range 로
  가져온다 (guest/README.md "Conventions", `js/core/distro.ts`).
- 데이터 디스크: 번들 안 템플릿(`unkernel.datadisk`)에서 만든 ext4.
  - 브라우저 워커 모드: OPFS `kwdisk/kwdata-v1`
  - 페이지 스레드: IndexedDB `kwdisk:kwdata-v1`
  - CLI: `--data FILE` (AGENTS.md "Easy to break")
- 안전 모드: 병합 루트가 부팅 불가면 그 부팅만 tmpfs upper 로 돈다.
- 그 밖: 9p 로 호스트 디렉터리 마운트 (vsock 위), loop, FUSE, overlayfs.

### 4.3 디스플레이와 GPU

| 경로 | 게스트 | 호스트 | 근거 |
| --- | --- | --- | --- |
| 프레임버퍼 | `/dev/fb0` (kwfb, XRGB8888) | 호스트가 메모리에서 직접 읽음, vsync 없음 | devices.md "kwfb" |
| GL (vtest) | Mesa virpipe -> vsock 1019 | virglrenderer(wasm, Emscripten) -> WebGL2 | gl.md |
| GL (DRM) | `/dev/dri/renderD128` virtio_gpu | kwvirtio -> VirtioGpu -> virglrenderer | gl.md, devices.md |
| Vulkan | `libvulkan_kw.so` ICD -> vsock 1018 | `js/core/vk-host.ts` WebGPU, SPIR-V -> WGSL (naga wasm) | vk/PROTOCOL.md |
| VA-API | `kw_drv_video.so` -> vsock 1024 | WebCodecs VideoDecoder/Encoder | va/PROTOCOL.md |
| Wayland | `wland` 릴레이 | 페이지의 wland 컴포지터가 게스트 메모리에서 픽셀 읽음 | README.md |

- WebGPU 가 아니라 WebGL2 를 고른 이유: Zink 는 logic op, transform
  feedback 등이 필요하고 Venus 는 host Vulkan 1.1 이 필요해서 (gl.md).
- GL 렌더러는 워커 모드에서도 페이지 스레드에 있다 (gl.md).
- 프레임버퍼는 연속 할당 최대 4 MiB 라 1M 픽셀이 넘는 모드는 축소된다.
- Node 에는 WebGL/WebGPU/WebCodecs 가 없어 `gl`, `vk`, `va` 는 무시된다.

### 4.4 입력, 오디오, 기타

- 입력: kwinput evdev (키보드, 마우스, 태블릿/터치). 디스플레이가 있을
  때만 존재 (devices.md "kwinput").
- 오디오: kwsnd, ALSA card 0 + OSS `/dev/dsp`, U8/S16_LE, 8~48 kHz,
  재생과 마이크 캡처. 페이지는 Web Audio worklet 으로 재생 (devices.md
  "kwsnd", README.md).
- 카메라: kwcam V4L2 (I420/NV12/YUYV, H.264 는 호스트 VideoEncoder).
- Web Serial -> kwserial, Web Bluetooth -> kwbt (가상 LE 컨트롤러),
  WebUSB -> kwusb, AF_VSOCK (kwvsock), 공유 메모리 (kwshm).

## 5. 네트워크

### 5.1 구조

```text
게스트 앱 -> Linux TCP/IP -> kwnet (Ethernet 프레임)
  -> NetStack (js/core/net.ts, JS 유저모드 스택)
     게스트 10.0.2.15 / GW 10.0.2.2 / DNS 10.0.2.3
     ARP, DHCP, DNS A, TCP 종단, UDP flow
  -> backend.connect(host, port)
     - Node CLI : directBackend()  = 호스트 소켓
     - 브라우저 : wispBackend()    = WebSocket 1개에
                  Wisp v1 스트림 다중화
  -> Wisp 서버 (기본 wss://wisp.unkernel.dev:6680/)
  -> 실제 인터넷 TCP 연결
```

- 게스트 TCP 연결은 JS 스택에서 종단되고, 연결마다 Wisp 스트림 하나로
  바뀐다 (js.md "Network").
- `fetchRoutes()` 로 지정 호스트의 평문 HTTP 는 브라우저 `fetch()` 로
  대신 처리한다. 페이지는 `deb.debian.org` 를 CORS 미러로 보낸다
  (js.md, web.md).
- Tailscale 옵션: JS 클라이언트가 DERP 릴레이 위로 WireGuard 를 돌린다
  (README.md "Join a tailnet").

### 5.2 지원과 미지원

| 항목 | 상태 (README.md "Known limits", js.md) |
| --- | --- |
| IPv4 TCP 아웃바운드 | 지원 |
| DNS | Wisp 에는 DNS 가 없어 198.18.0.0/15 가짜 주소 할당, 실제 해석은 Wisp 서버가 연결할 때 |
| UDP | Node direct 는 지원. 페이지 기본 Wisp 서버는 UDP 를 안 실어서 DHCP/DNS 외엔 없음 |
| IPv6 | 미지원 (AAAA 는 빈 응답) |
| ICMP | 게이트웨이 핑만 |
| 인바운드 | 미지원. 대신 `vm.connect()`, `vm.fetch()`, `--forward` 가 vsock 으로 게스트 서버에 접근. 예외: tailnet 피어 |
| half-close | Wisp 에서 `shutdown(SHUT_WR)` 이 서버에 전달 안 됨 |

### 5.3 바깥에서 보이는 IP 가 프록시 IP 인 이유

- 브라우저는 raw TCP 소켓을 못 연다. 그래서 게스트 패킷은 브라우저 밖으로
  나가지 않고, JS 스택이 TCP 를 끊어 "호스트:포트 로 연결해 달라" 는
  Wisp 요청으로 바꾼다.
- 실제 TCP 연결은 Wisp 서버가 자기 소켓으로 맺는다. 따라서 목적지 서버가
  보는 출발지 IP 는 Wisp 서버(기본은 프로젝트 서버)의 IP 다.
- 같은 이유로 Wisp 서버는 목적지 주소와 평문 바이트를 볼 수 있다.
  HTTPS 내용은 못 본다 (README.md "Try it in the browser").
- 기본 서버는 허용된 Origin 만 받는다. 다른 곳에 호스팅하면
  `KW_WISP=` 로 빌드하거나 `?wisp=` 로 자기 프록시를 지정해야 한다.
- Node CLI 는 `directBackend()` 라서 호스트 머신 IP 로 나간다.

## 6. 스레드와 동시성

- 인라인 모드: 커널이 페이지 메인 스레드에서 돈다. JSPI 덕분에 커널이
  멈춰도 이벤트 루프로 돌아올 수 있다. 20 ms 마다 양보 (kernel.md).
- 워커 모드: 커널이 Web Worker 에서 돌고, 메인 스레드는 모듈을 컴파일해
  `WebAssembly.Module` 을 넘긴다. 디스크·네트워크는 워커가 spec 으로
  직접 만든다 (js.md "Worker mode").
- 공유 transport: 입력·리사이즈·evdev·프레임은 SharedArrayBuffer 링으로
  오가고, 커널은 슬라이스 끝의 `clock_time_get` 에서 링을 비우고 IRQ
  비트를 세팅한다. UP 커널 자체 메모리는 공유가 아니다 (kernel.md,
  web.md 590행).
- SMP: 커널 워커가 CPU 1..N 을 중첩 Web Worker 로 띄우고, 공유
  `WebAssembly.Memory` 위에서 wasm atomics 로 동기화. 다른 CPU 를
  기다리는 블로킹이 필요해서 메인 스레드에선 불가 (README.md
  "Run it in a worker").
- 필요 조건 (web.md "Engines", "Several CPUs"):
  - crossOriginIsolated (COOP `same-origin` + COEP `require-corp`).
    `web/vite.config.ts` 가 모든 응답과 워커 스크립트에 붙인다.
  - `Atomics.waitAsync`, 중첩 dedicated worker, Module/공유 메모리
    postMessage.
  - SMP 는 Chromium 에서만 실행 확인됨.
- 격리되지 않은 페이지(평문 http LAN 등)에선 워커 모드·SMP 가 꺼지고
  UP 인라인으로 떨어진다.
- 기본 CPU 수: 하드웨어 스레드의 절반, 데스크톱 최대 4, Firefox·폰 2.

## 7. 배포 형태

### 7.1 웹 페이지 (`web/`, unkernel.dev)

- 약 10 MB 다운로드 후 React 데스크톱(Dock, 터미널, 설정, 앱 런처).
- URL 옵션 (README.md):

| 파라미터 | 뜻 |
| --- | --- |
| `?mem=512` | 게스트 메모리 MiB (기본은 `autoMemoryMiB()`: 데스크톱 2048, 폰 512) |
| `?append=` | 커널 명령줄 추가 |
| `?net=0` | 네트워크 없음 |
| `?wisp=wss://...` | 자기 Wisp 프록시 |
| `?jit=0` | 인터프리터만 |
| `?data=0` | 영속 디스크 없음 |
| `?worker=0` | 메인 스레드에서 커널 |
| `?cpus=N` | SMP CPU 수 |
| `?gl=0` | 게스트 GL 끔 |

- 게스트 웹서버 미리보기: `/vm/<vmId>/<port>/` 를 iframe 으로 (web.md
  "Guest preview").

### 7.2 Node CLI (`js/cli.ts`, `npx unkernel`)

- 기본 Alpine, 호스트 소켓 네트워크, Ctrl-] 종료. 이미지는
  `~/.cache/unkernel` 에 캐시.
- 주요 옵션: `--distro debian|none|파일|URL`, `--data FILE`,
  `--display --sound`, `--mem`, `--no-net`, `--mount .:/work`,
  `--forward 8000:80`, `--timeout`, `--input`, `--cpus`, `--restore`.
- 종료 코드: 0 poweroff, 1 halt, 2 restart, 124 timeout, 253 panic,
  254 wasm trap, 255 fatal (README.md "Run it from the terminal").

### 7.3 SDK (npm `unkernel`, MIT)

- `createKernel({ distro, net, disks, mounts, commands, display, sound,
  gl, gpu, vk, va, worker, cpus, memoryMiB, jit, restore ... })`.
- `vm.exec()`, `vm.spawn()` (pty/파이프), 호스트 명령
  (`/run/kw/bin/NAME`), `vm.mount()` (9p), `vm.vsock`, `vm.shm`,
  `vm.connect()`, `vm.fetch()`, `vm.snapshot()` (README.md, docs/1.sdk).
- 디스크: `openDisk()`, `openHttpDisk()` (쓰기는 IndexedDB),
  `openDataDisk({ backend: "opfs" })`.
- 같은 커널 파일이 Node 와 브라우저에서 돈다. 한 스레드에 커널 하나.

## 8. 제약, 한계, 보안 경계

### 8.1 제약과 한계 (문서 근거)

- 게스트 CPU 는 aarch64 만 (ARMv8.0-A + FP/AdvSIMD/crypto/CRC32/LSE).
  SVE, PAC, BTI, MTE, top-byte-ignore 없음 (kernel.md).
- CPU 집약 작업은 네이티브보다 한참 느림 (3.5절).
- 커널의 wasm trap 은 세션 종료. 커널 스택 오버플로 감지 없음.
- 큰 syscall 하나가 오래 걸리면 그동안 IRQ/타이머 점검이 밀린다
  (kernel.md "IRQs and time").
- 메모리는 시작 시 고정 크기, 4 GiB 미만.
- 네트워크 제약 (5.2절), SMP 스냅숏은 같은 CPU 수에서만 복원.
- JSPI 가 없는 브라우저는 못 돈다.

### 8.2 보안 경계 (샌드박스로서의 의미)

이 절은 문서에 "보안 모델" 항목이 따로 없어서, 위 사실들에서 추론한
내용이다.

- 게스트 코드(커널 포함)는 전부 wasm 선형 메모리 안에서만 돈다.
  JIT 출력도 `WebAssembly.Module` 이라 브라우저 wasm 검증을 거친다.
  따라서 1차 경계는 브라우저의 wasm/탭 샌드박스다.
- 게스트 root 권한(`sudo` 무암호)은 게스트 안에서의 권한일 뿐이다.
- 호스트로 나가는 통로는 JS 가 제공한 import 뿐이다: 디스크, Wisp,
  fetchRoutes, vsock, 9p 마운트, 호스트 명령, Web Serial/USB/Bluetooth.
  SDK 사용자가 `nodeFs()` 나 `directBackend()`, `commands` 를 열면 그만큼
  게스트가 호스트에 닿는다. 경계의 크기는 임베더가 정한다.
- 브라우저에서 USB/Serial/Bluetooth 는 사용자 클릭과 권한 선택이 있어야
  붙는다 (README.md).
- 네트워크 측면: Wisp 서버가 평문 트래픽을 볼 수 있으므로 프록시 운영자를
  신뢰해야 한다.
- 커널 안의 버그(게스트 커널 익스플로잇)는 wasm 안에 갇힐 것으로
  예상되지만, 이에 대한 프로젝트의 명시적 위협 모델은 확인 못 함.

## 9. 활용 아이디어

- 서버 없는 리눅스 실습장: 강의·문서 페이지에 셸을 넣고 OPFS 로 진도
  보존.
- 신뢰 못 할 스크립트·바이너리 격리 실행: Node SDK 에서 `exec()` 로
  돌리고 마운트·네트워크를 최소로 연다.
- CI/재현 테스트: CLI 의 `--input`, `--timeout`, 종료 코드, 스냅숏으로
  결정적 부팅 상태에서 시작.
- 브라우저 하드웨어 도구: Web Serial/USB 로 esptool, adb, fastboot 를
  설치 없이 제공.
- 에이전트용 일회성 샌드박스: `commands` 로 호스트 함수를 노출하고
  vsock/`vm.fetch()` 로 게스트 서버와 통신.
