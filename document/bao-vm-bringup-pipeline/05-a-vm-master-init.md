# 5. A — vm_master_init

← [4. allocation_init](04-vm-allocation-init.md) | [목차](README.md) | 다음 → [6. B vm_cpu_init](06-b-vm-cpu-init.md)

- **주체**: VM master만
- **요약**: VM 메타데이터·에뮬 리스트·배리어 토큰 초기화 (master만)
- **왜 필요한가**: 여러 pCPU가 같은 순서로 조립하려면 '누가 맵을 깔지(`vm->master`)'와 '몇 명이 모일지(sync 인원)'가 먼저 정해져야 함.
- **동기화**: 직후 `cpu_sync_barrier(vm_init_sync)` — VM에 배정된 전원이 여기서 처음으로 다 모임.

**개념 보충**

- `vm_init`의 배리어 6개는 전부 이 토큰 하나로 동작. 'n명이 모였는가'가 순서 보장의 전부라서 `cpu_num`·배정이 틀어지면 여기서 영구 데드락.
- 배리어는 '통신'이 아니라 '모일 때까지 멈춤'. master가 쓴 데이터가 다른 코어에 보이는 건 spinlock·fence가 담당.

## `src/core/vm.c` (L15–26)

```c
15 │ static void vm_master_init(struct vm* vm, const struct vm_config* vm_config, vmid_t vm_id)
16 │ {
17*│     vm->master = cpu()->id;
18 │     vm->config = vm_config;
19 │     vm->cpu_num = vm_config->platform.cpu_num;
20 │     vm->id = vm_id;
21 │     vm->lock = SPINLOCK_INITVAL;
22 │
23*│     list_init(&vm->emul_mem_list);
24*│     list_init(&vm->emul_reg_list);
25*│     cpu_sync_init(&vm->sync, vm->cpu_num);
26 │ }
```

**해석**

- **L17** — `vm->master` = 자기 물리 ID. 이후 D/E/F의 `if (master)` 분기 기준이 되는 값.
- **L23–24** — 에뮬 핸들러 리스트 — E의 `vgic_init`이 GICD MMIO를 여기 등록 → 런타임에 aborts.c가 이 리스트를 검색.
- **L25** — 이 VM 소속 코어 수(`cpu_num`)짜리 배리어 토큰. B/C/D/E/F 사이사이의 모든 `vm->sync` 배리어가 이걸 씀.

## `src/core/inc/cpu.h` — 배리어의 실제 동작 (L109–131)

```c
109 │ static inline void cpu_sync_init(struct cpu_synctoken* token, size_t n)
110 │ {
111 │     token->lock = SPINLOCK_INITVAL;
112*│     token->n = n;
113*│     token->count = 0;
114*│     token->ready = true;
115 │ }
116 │
117 │ static inline void cpu_sync_barrier(struct cpu_synctoken* token)
118 │ {
119 │     // TODO: no fence/barrier needed in this function?
120 │
121 │     size_t next_count = 0;
122 │
123 │     while (!token->ready) { }
124 │
125 │     spin_lock(&token->lock);
126*│     token->count++;
127*│     next_count = ALIGN(token->count, token->n);
128 │     spin_unlock(&token->lock);
129 │
130*│     while (token->count < next_count) { }
131 │ }
```

**해석**

- **L112–114** — 토큰 = {인원 n, 카운터 0, ready}. `vm_master_init`의 `cpu_sync_init`은 n = cpu_num(이 VM 소속 코어 수).
- **L126–127** — 도착하면 count++, 목표치 = count를 n의 배수로 올림(ALIGN). n명째가 도달해야 count == next_count가 되어 열림.
- **L130** — OS도 스레드도 없으니 스핀(busy-wait). 깨우는 쪽 없이 count만 폴링.
- **L123** — ready가 false면 대기 — master가 init하기 전에 secondary가 먼저 도착해도 안전.

---

← [4. allocation_init](04-vm-allocation-init.md) | [목차](README.md) | 다음 → [6. B vm_cpu_init](06-b-vm-cpu-init.md)
