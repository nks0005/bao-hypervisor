# aarch64 load 경로 (qemu-test)

QEMU `-kernel bao.bin` → EL2 진입 → guest 출력까지.

## 1. `boot.S` (`src/arch/armv8/aarch64/boot.S`)

모든 pCPU가 같은 엔트리(`_el2_entry` / `_reset_handler`)로 들어옴. MMU·캐시 off.

1. **MPIDR → cpu id** — `mrs MPIDR_EL1` → `mpidr_to_cpu_id` → `x0 = cpu_id`
2. **이미지 로드 주소 저장** — `adrp _image_start` → `img_addr` (물리 로드베이스, QEMU는 `0x40000000`)
3. **벡터 설치** — `VBAR_EL2 = _hyp_vector_table`
4. **cpu id linearize** — 클러스터 수 반영해 0..N-1로 맞춤
5. **CPU_MASTER 확정** — 선착(또는 `CPU_MASTER_FIXED`) 1명을 hyp BSP로. `x9 = !is_master`
6. **캐시 invalidate** + `ic iallu`
7. **`boot_arch_profile_init`** — 페이지 테이블/MMU ON, 이후 VA `0xfd80_0000_0000` 세계
8. **스택 설정** — `SPSel` + `tpidr_el2` 기준 SP
9. **master만** BSS clear → `_boot_barrier = 2`
10. **전 코어** barrier 대기 → **`b init`** (`x0 = cpu_id`)

### QEMU에서 단계 로그 보기 (`BOOT_TRACE=y`)

```bash
make PLATFORM=qemu-aarch64-virt CONFIG=qemu-test BOOT_TRACE=y \
     CROSS_COMPILE=$HOME/toolchains/llvm-18/usr/lib/llvm-18/bin/clang

qemu-system-aarch64 -M virt,virtualization=on,gic-version=3 \
    -cpu cortex-a53 -smp 4 -m 256M -nographic \
    -kernel bin/qemu-aarch64-virt/qemu-test/bao.bin
```

기대 출력 (primary core만, PL011 직출력):

```
[boot] 1 mpidr_to_cpu_id
[boot] 2 img_addr
[boot] 3 VBAR_EL2
[boot] 4 cpu_id linearize
[boot] 5 CPU_MASTER
[boot] 6 cache invalidate
[boot] 7 boot_arch_profile_init (MMU ON)
[boot] 8 stack
[boot] 9 BSS + barrier
[boot] 10 -> init
Bao Hypervisor ...
guest: hello from bao vm
```

구현 메모:
- `BOOT_TRACE`는 make 매크로 → `-DBOOT_TRACE` + qemu `BOOT_TRACE_UART=0x09000000`
- MMU ON 이후에도 UART를 쓰려고 `armv8-a/.../boot.S`에서 0..1GiB device identity map을 남김 (study용, 기본 빌드에는 영향 없음)
- 기본 빌드(`BOOT_TRACE` 미지정)는 매크로가 no-op

## 2. `init.c` (`src/core/init.c` → `void init(cpuid_t cpu_id)`)

C 진입. 순서가 고정되어 있음.

1. **`cpu_init`** — per-CPU 구조체, 자기 id/`CPU_MASTER` 관계
2. **`mem_init`** — 페이지풀·메모리 관리
3. **`platform_init`** — 플랫폼(virt) 초기화
4. **`console_init`** — PL011 매핑·enable
5. **master만 배너** — `Bao Hypervisor ...` (qemu-test에서 관측)
6. **`interrupts_init`** — GIC
7. **`vmm_init`** — VM 생성·로드 → guest로 `ERET`
8. (정상 경로에선 도달 안 함) `while (1)`
