# hyp master (CPU_MASTER) 심화 — 분야별 정리

> **이 폴더의 목적**: Bao의 hyp master(보드 전체 마스터 코어 1명)가 하는 일을 **분야별로** 나누고,
> 각 분야를 이해하는 데 필요한 **배경 이론·개념 지식**부터 실제 코드 해석까지 한 파일에 담은 학습 자료.
>
> [bao-vm-bringup-pipeline](../bao-vm-bringup-pipeline/README.md)의 [appendix-hyp-master.md](../bao-vm-bringup-pipeline/appendix-hyp-master.md)가
> "무엇을 하는가"의 압축 요약이라면, 이 폴더는 "**왜 그래야 하는가**"를 배경부터 설명하는 확장판.

## 표기 규칙

- 코드 블록 왼쪽 숫자 = **실제 파일의 라인 번호** (예: ` 92 │`)
- 숫자 뒤 `*` = **핵심 라인** (예: ` 92*│`)
- 코드 스니펫은 리포지토리 **원문 그대로** (이 레포의 한국어 주석 포함)
- 각 파일 구성: **배경 지식 → 실제 코드 + 해석 → 왜 master만인가 → 이해 체크**

## 읽는 순서 (부팅 순서와 동일)

| # | 파일 | 분야 | hyp master가 하는 일 |
|---|------|------|----------------------|
| 1 | [01-boot-bss-barrier.md](01-boot-bss-barrier.md) | 부팅·어셈블리·메모리 모델 | CPU_MASTER 확정, BSS 클리어, `_boot_barrier` |
| 2 | [02-cpu-sync-ipi.md](02-cpu-sync-ipi.md) | 코어 간 동기화 | `cpu_glb_sync` 배리어 토큰, IPI 핸들러 테이블 |
| 3 | [03-memory-pagepool-config.md](03-memory-pagepool-config.md) | 메모리 관리 | 페이지 풀, config 로딩, 예약, 캐시 컬러링 |
| 4 | [04-platform-console-uart.md](04-platform-console-uart.md) | 보드 하드웨어·출력 | 핀 mux·클럭, UART 개설, 배너 |
| 5 | [05-interrupts-gic.md](05-interrupts-gic.md) | 인터럽트 (GIC) | GICD 초기화, maintenance/IPI IRQ 예약, NUM_LRS |
| 6 | [06-vmm-entry-smmu-shmem.md](06-vmm-entry-smmu-shmem.md) | 가상화 진입 | HCR, parange, SMMU, shmem, remio, vm_assign |
| 7 | [07-master-model-summary.md](07-master-model-summary.md) | 총정리 | 두 master 모델, publish 패턴, 전체 타임라인 |

## 전체 타임라인 한눈에

```
리셋
 │  [파일 1] boot.S ─ 모든 코어 동시 실행 → 1명만 CPU_MASTER 확정
 │                    master: BSS 클리어 → _boot_barrier 해제
 ▼
init() ─┬─ [파일 2] cpu_init        master: 전역 배리어 토큰·IPI 테이블
        ├─ [파일 3] mem_init        master: 페이지 풀·config·예약
        ├─ [파일 4] platform_init   master: UART 핀 mux·클럭
        ├─ [파일 4] console_init    master: UART 맵·enable → 배너
        ├─ [파일 5] interrupts_init master: GICD·maintenance·IPI
        └─ [파일 6] vmm_init 진입부 master: parange·SMMU·shmem·remio·vm_assign
 ▼
vmm_assign_vcpu ─ hyp master의 특별 임무 끝.
                  이후엔 다른 코어와 동등하게 VM에 합류 (첫 합류면 VM master 겸임)
                  → VM 초기화(0~F) → vcpu_run → 게스트
```

## 배경 지식 맵 (어디서 뭘 배우나)

| 배경 개념 | 배우는 파일 |
|-----------|------------|
| 리셋 후 상태, MPIDR, .bss, ELF 섹션 | 파일 1 |
| ARM 메모리 모델 (acquire/release, stlr/ldar) | 파일 1, 7 |
| spinlock, 배리어, busy-wait, circular queue, IPI | 파일 2 |
| PA/VA, MMU, 페이지, stage-1 vs stage-2 | 파일 3, 6 |
| 링커 심볼, 재배치, config blob | 파일 3 |
| 캐시 (레벨·라인·set/way), 캐시 컬러링 | 파일 3 |
| MMIO, device memory, UART, 핀 mux, 클럭 트리 | 파일 4 |
| GICv3 (GICD/GICR/ICC), SGI/PPI/SPI, IRQ 상태 머신, LR | 파일 5 |
| HCR_EL2, PARange, VTCR/VTTBR, TLB/VMID | 파일 6 |
| SMMU (stream ID, context bank), shmem IPC | 파일 6 |
| 두 master 모델, publish 패턴 총정리 | 파일 7 |
