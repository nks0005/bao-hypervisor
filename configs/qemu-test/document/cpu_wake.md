# Secondary pCPU wake — MPIDR 구한 뒤 SMC로 깨운다

> **Claim:** master가 **선형 cpuid → MPIDR** 로 바꾼 다음, **`smc #0` (PSCI `CPU_ON`)** 으로 EL3에 부탁해 secondary를 깨운다. entry PC는 **`img_addr`**(= bao `_el2_entry`).  
> **한 줄:** `mpidr = cpu_id_to_mpidr(i)` → `smc_call(PSCI_CPU_ON, mpidr&AFF, img_addr, 0)`.

코드: `armv8-a/cpu.c` · `platform.c` · `armv8-a/psci.c` · `armv8-a/smc.c` · `boot.S`(`img_addr`) · `cpu.c`  
연결: [linker_addr.md](linker_addr.md) · [load.md](load.md)

---

## 0. 30초 복습

| 단계 | 하는 일 |
|---|---|
| ① | `cpu_core_id` = 0..N-1 **인덱스** (자기 자신 skip) |
| ② | `cpu_id_to_mpidr` → **MPIDR** (“어느 물리 코어”) |
| ③ | `psci_cpu_on` → Aff 마스크 후 **`smc #0`** |
| ④ | EL3가 secondary **PC=`img_addr`** 로 릴리스 |
| ⑤ | secondary도 같은 `boot.S` → `cpu_glb` barrier 합류 |

```text
[psci] CPU_ON cpu1 mpidr=0x80000001 entry=0x40080000 … result=0
[psci] cpu1 woke -> PC entry=… (same boot.S)
[sync] cpu0..3 cpu_glb@cpu_init enter/leave
```

---

## 1. 최종 멘탈 모델

```text
master (EL2 bao)
  for i in 0..cpu_num-1, i != me:
      mpidr = platform_arch_cpuid_to_mpidr(i)   // index → 하드웨어 이름
      psci_cpu_on(mpidr, load_addr=img_addr, 0)
          │
          ├─ mpidr & 0xffffff          // RES1 등 제거, Aff만
          └─ smc #0
               x0=PSCI_CPU_ON  x1=Aff  x2=entry  x3=ctx
                    │
                    ▼
              EL3 / QEMU PSCI
                    │  대상 코어 ON, PC:=entry, x0:=ctx
                    ▼
              secondary: _el2_entry → boot.S → init → cpu_init → barrier
```

bao는 전원 레일을 직접 안 만진다. **MPIDR로 대상을 지정하고 SMC로 깨워 달라고 요청**할 뿐.

---

## 2. Why

| 제약 | 대응 |
|---|---|
| 리셋 후 보통 한 코어만 소프트웨어 실행 | master가 나머지를 명시적 ON |
| 코어 식별은 선형 id가 아님 | **MPIDR** (affinity). index→MPIDR 변환 |
| HV가 전원 제어를 직접 하면 보드마다 깨짐 | **PSCI + SMC → EL3** 표준 경로 |
| 깨운 뒤 어디서 실행? | entry = **`img_addr` 값** ([linker_addr.md](linker_addr.md)) |

---

## 3. 앵커 — 세 파일

### 3.1 index → MPIDR (`platform.c`)

```c
/* armv8-a/cpu.c */
unsigned long mpidr = cpu_id_to_mpidr(cpu_core_id);
/* → platform_arch_cpuid_to_mpidr(&platform, id) */
```

| 입력 | 출력 |
|---|---|
| bao `cpuid` 0..N-1 | 하드웨어 MPIDR |

변환 우선순위:

1. `mpidr_table` 있으면 `table[cpuid]`
2. 아니면 `clusters`로 (cluster, core) → Aff 조립 (예: cluster1 core1, MT=0 → **`0x101`**)
3. 둘 다 없으면 (qemu virt) `mpidr = cpuid`

항상 `| MPIDR_RES1` (`0x80000000`) — AArch64에서 bit31은 RES1.  
**로그의 `0x8…`는 cpu 8번이 아니라 이 비트.** PSCI에는 `mpidr & 0xffffff`만 넘어간다.

**qemu virt:** table/clusters 없음 → `0x80000001`, `0x80000002`, `0x80000003`.

### 3.2 MPIDR + entry로 깨우기 요청 (`armv8-a/cpu.c`)

```c
if (cpuid == CPU_MASTER) {
    for (size_t cpu_core_id = 0; cpu_core_id < platform.cpu_num; cpu_core_id++) {
        if (cpu_core_id == cpuid) continue;
        unsigned long mpidr = cpu_id_to_mpidr(cpu_core_id);
        int32_t result = psci_cpu_on(mpidr, load_addr, 0);
        /* load_addr == img_addr — PC. 세 번째 0 == context_id → 깨운 코어 x0 */
        if (!(result == PSCI_E_SUCCESS || result == PSCI_E_ALREADY_ON))
            ERROR(...);
    }
}
```

호출 체인: `init` → `cpu_init` → `cpu_arch_init(img_addr)` → `cpu_arch_profile_init` (여기).

### 3.3 PSCI → SMC (`psci.c` / `smc.c`)

```c
/* psci.c */
psci_target = target_cpu & MPIDR_AFF_MSK;
return smc_call(PSCI_CPU_ON, psci_target, entrypoint, context_id, NULL);

/* smc.c — x0..x3에 넣고 */
asm volatile("smc #0");  /* EL2 → EL3 */
return r0;               /* SUCCESS / ALREADY_ON / … */
```

| 레지스터 | 값 |
|---|---|
| x0 | `PSCI_CPU_ON` |
| x1 | target Aff |
| x2 | entrypoint (`img_addr`) |
| x3 | context_id (`0`) |

QEMU는 ATF 대신 **내장 PSCI**가 같은 계약을 수행.

---

## 4. 깨운 뒤

secondary PC = `img_addr` → **같은 `boot.S` 처음부터**.  
`x9=!master`로 BSS/글로벌 PT 등 skip → `cpu_init`에서 wake 루프 skip → `cpu_glb` 합류.

master는 wake **후** `cpu_sync_init`. secondary는 `ready==false`면 스핀 — 계약이지 버그 아님.

---

## 5. 두 레이어 (혼동 금지)

| 레이어 | 깨우는 주체 | entry |
|---|---|---|
| **pCPU (hyp)** | master `psci_cpu_on` + SMC | `img_addr` (bao) ← **이 문서** |
| **vCPU (guest)** | guest PSCI | guest entry (qemu-test guest.S 미구현) |

---

## 6. Self-check

1. 깨우기 한 줄로?  
2. `0x80000001`에서 `0x8`은?  
3. entry는 `&img_addr`인가 `img_addr`인가?  
4. bao가 직접 코어 전원을 켜나?

<details><summary>답</summary>

1. **MPIDR 구하고 SMC(`PSCI_CPU_ON`)로 깨운다.**  
2. **`MPIDR_RES1` (bit31)**. Aff는 `0x1`.  
3. **`img_addr` 값** (= `_el2_entry`).  
4. **아님.** EL3에 SMC로 부탁.

</details>

---

## 7. 재방문

- **기억:** index → **MPIDR** → **SMC `CPU_ON`(entry=`img_addr`)** → 같은 `boot.S` → `cpu_glb`  
- **열어볼 것:** `armv8-a/cpu.c`, `platform.c`, `psci.c`, `smc.c`  
- **값의 출처:** [linker_addr.md](linker_addr.md)
