# qemu-test 학습 노트 목차

읽는 순서 (권장):

| # | 문서 | Claim (한 줄) |
|---|---|---|
| 1 | [load.md](load.md) | `-kernel` → `boot.S` → `init` → guest 관측 경로 |
| 2 | [qemu-print.md](qemu-print.md) | 출력 = PL011 MMIO store + `-serial stdio` |
| 3 | [cpu_wake.md](cpu_wake.md) | secondary pCPU = PSCI `CPU_ON(mpidr, img_addr)` |
| 4 | [linker_addr.md](linker_addr.md) | `img_addr` 칸=`.datanocopy`, 값=boot이 기록 |
| 5 | [mem_.md](mem_.md) | `mem_init` = AS 연결 + page_pool 장부 + barrier (배경 포함) |
| — | [summary.md](summary.md) | boot → cpu_init 한 줄 요약 |

실행: `./configs/run/run.sh` (`BOOT_TRACE=y`, Ctrl-C 종료)

공통 규칙: **Claim → 30초 복습 → 멘탈 모델 → Why → 앵커 → 실패/Self-check**. 추측 금지 — 파일 경로를 연다.
