# undroid

브라우저 탭 하나에서 **안드로이드 13**(LineageOS 20)을 띄운다.

[unkernel](https://github.com/pithings/unkernel)(리눅스 커널을 WebAssembly 로 컴파일해 브라우저에서 돌리는 프로젝트) 위에, 우리가 커널에 `binder`/`binderfs` 를 넣고 Waydroid 를 올려 안드로이드 유저스페이스(servicemanager · zygote64 · system_server · SurfaceFlinger · SystemUI · Launcher3)를 부팅시킨 실험이다.

- 네이티브 wasm 리눅스 커널 위에서 aarch64 안드로이드가 돈다 (유저 바이너리는 kwemu 가 JIT 에뮬레이션).
- 화면은 unkernel 의 Wayland 경로(wland + kwshm)로 **인코딩 없이** 브라우저 페이지에 바로 그려진다. scrcpy 불필요.
- 접속자마다 브라우저 안에서 각자 독립 실행. 서버는 정적 파일만 내려준다.

## 스크린샷

| 부팅 중 | 부팅 완료 |
|---|---|
| ![booting](docs/img/android-phone-booting-in-browser.png) | ![systemui](docs/img/android-systemui-in-browser.png) |

브라우저 탭 안에 안드로이드 "Phone is starting…" 화면과, 상태바·하단 네비게이션 바가 있는 SystemUI 가 그대로 뜬다.

## 핵심 사실

- **커널**: 리눅스 7.3.4 (wasm). `arch/wasm`. binder 는 `MMU && NET` 만 의존하고 `CONFIG_ANDROID` 게이트가 없어, 패치 없이 컴파일·링크된다 (`binder_alloc` 가 `vmap` 대신 `vm_insert_page` 를 써서 unkernel 의 `VMALLOC_FLAT` 제약에 안 걸림).
- **SMP 필수**: UP(1 CPU)에서는 소프트웨어 렌더로 zygote 가 굶어 부팅 불가. **SMP 4 CPU 에서 약 2분에 `sys.boot_completed=1`**.
- **콜드 부팅 ~8분**: aarch64 JIT 에뮬레이션 + 소프트웨어 렌더라 느리다. → 스냅샷 복원으로 수초 단축이 진행 중(아래 로드맵).
- **PID1 직행(데비안/LXC 없이)은 보류**: AOSP vendor 를 aarch64+virtio-gpu 로 새로 빌드해야 하고(~250GB 체크아웃, 수 주), 이 레포의 [PID1 명세](docs/pid1-direct-spec.md)에 근거와 설계를 정리해 뒀다.

## 문서

- [BUILD.md](BUILD.md) — 다른 머신에서 처음부터 빌드하는 전체 절차 (커널 binder 패치 → SMP 빌드 → Waydroid 이미지 → 서버).
- [docs/architecture.md](docs/architecture.md) — unkernel 아키텍처 분석 (커널 포팅, kwemu JIT, 장치, 네트워크, 스냅샷).
- [docs/pid1-direct-spec.md](docs/pid1-direct-spec.md) — "안드로이드를 커널 PID1 로 직접" 경로의 명세와 공수 (별도 빌드용).
- [docs/experiment-log.md](docs/experiment-log.md) — 실험 전 과정 기록 (16 섹션).

## 로드맵

- [ ] 스냅샷 베이킹: 부팅 완료 상태를 메모리+장치 스냅샷으로 구워 `?restore=` 로 수초 복원 (콜드 8분 제거)
- [ ] 키오스크 풀스크린: `?kiosk=1` 로 데비안 데스크톱 숨기고 안드로이드만 전체화면
- [ ] 경량화: 해상도·서비스 최소화, 스냅샷 압축
- [ ] (장비 생기면) PID1 직행 — [명세](docs/pid1-direct-spec.md) 참고

## 라이선스 / 출처

- 업스트림 [unkernel](https://github.com/pithings/unkernel) 은 이 레포에 복사하지 않는다. 빌드는 BUILD.md 가 업스트림을 클론해 패치를 적용하는 방식.
- 이 레포에는 **우리가 추가한 것만** 둔다: binder 커널 설정 패치, Waydroid 자동시작·이미지 스크립트, 문서.
- Waydroid / LineageOS / AOSP 는 각자의 라이선스(GPL/Apache 등)를 따른다.
