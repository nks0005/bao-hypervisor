# 7. C — vm_vcpu_init

← [6. B vm_cpu_init](06-b-vm-cpu-init.md) | [목차](README.md) | 다음 → [8. D vm_mem_prot_init](08-d-vm-mem-prot-init.md)

- **주체**: 해당 VM 소속 전원
- **요약**: vCPU ID 계산, vCPU↔pCPU 1:1 연결, 아키 초기화 + 리셋 (전원)
- **왜 필요한가**: 이 1:1 고정 짝이 Bao의 '스케줄링' 전부. PC=config.entry로 리셋해 두면 이후 eret 한 번에 게스트가 시작됨.
- **동기화**: 직후 barrier — 전원이 vCPU를 확정한 뒤 D(master)로.

**개념 보충**

- vCPU = 구조체 하나: `{ id, phys_id, regs(저장 컨텍스트), arch(vmpidr·psci·vgic) }`. 하드웨어에 '가상 CPU' 부품이 있는 게 아니라, eret 직전에 이 구조체를 실제 레지스터에 쏟아붓는 방식.
- 1:1 고정이라 vCPU를 다른 pCPU로 옮기는 마이그레이션 코드가 아예 없음.

## `src/core/vm.c` — vm_calc_vcpu_id / vm_vcpu_init (L35–59)

```c
35 │ static vcpuid_t vm_calc_vcpu_id(struct vm* vm)
36 │ {
37 │     vcpuid_t vcpu_id = 0;
38*│     for (size_t i = 0; i < cpu()->id; i++) {
39*│         if (!!bit_get(vm->cpus, i)) {
40*│             vcpu_id++;
41 │         }
42 │     }
43 │     return vcpu_id;
44 │ }
45 │
46 │ static void vm_vcpu_init(struct vm* vm, const struct vm_config* vm_config)
47 │ {
48 │     vcpuid_t vcpu_id = vm_calc_vcpu_id(vm);
49 │     struct vcpu* vcpu = vm_get_vcpu(vm, vcpu_id);
50 │
51*│     vcpu->id = vcpu_id;
52*│     vcpu->phys_id = cpu()->id;
53 │     vcpu->vm = vm;
54 │     vcpu->active = true;
55*│     cpu()->vcpu = vcpu;
56 │
57*│     vcpu_arch_init(vcpu, vm);
58*│     vcpu_arch_reset(vcpu, vm_config->entry);
59 │ }
```

**해석**

- **L38–41** — 자기보다 작은 물리 ID 중 `vm->cpus`에 켜진 비트 수 = 내 vcpu_id. 그래서 B의 비트맵 완성(배리어)이 선행 조건.
- **L51–55** — vCPU↔pCPU 1:1 고정. 이 짝은 런타임에 바뀌지 않음 — 스케줄러가 없다는 뜻.
- **L57–58** — 아키 초기화(아래 블록) + 레지스터 리셋(PC = config.entry).

## `src/arch/armv8/vm.c` — vcpu_arch_init (L50–59)

```c
50 │ void vcpu_arch_init(struct vcpu* vcpu, struct vm* vm)
51 │ {
52*│     vcpu->arch.vmpidr = vm_cpuid_to_mpidr(vm, vcpu->id);
53 │     sysreg_vmpidr_el2_write(vcpu->arch.vmpidr);
54 │
55*│     vcpu->arch.psci_ctx.state = vcpu->id == 0 ? ON : OFF;
56 │     vcpu->arch.psci_ctx.lock = SPINLOCK_INITVAL;
57 │
58*│     vgic_cpu_init(vcpu);
59 │ }
```

**해석**

- **L52–53** — 게스트가 읽는 MPIDR은 vMPIDR로 가짜 제공 — VM 안 CPU 토폴로지는 vcpu_id 기준 0..N-1로 평탄화.
- **L55** — vCPU0만 ON, 나머지 OFF. 이 한 줄이 '게스트는 BSP 1개로 부팅'을 결정.
- **L58** — 이 코어의 가상 GIC CPU 인터페이스(List Register 상태 등) 초기화.

## `src/arch/armv8/vm.c` — vm_cpuid_to_mpidr (L34–48)

```c
34 │ static unsigned long vm_cpuid_to_mpidr(struct vm* vm, vcpuid_t cpuid)
35 │ {
36 │     if (cpuid > vm->cpu_num) {
37 │         return ~(~MPIDR_RES1 & MPIDR_RES0_MSK); // return an invlid mpidr by
38 │                                                 // inverting res bits
39 │     }
40 │
41*│     unsigned long mpidr = cpuid | MPIDR_RES1;
42 │
43*│     if (vm->cpu_num == 1) {
44*│         mpidr |= MPIDR_U_BIT;
45 │     }
46 │
47 │     return mpidr;
48 │ }
```

**해석**

- **L41** — 가상 MPIDR = vcpu_id 그대로(aff0 = 코어 번호). VM 안에선 물리 배치와 무관하게 0..N-1로 평탄화.
- **L43–44** — 단일 코어 VM이면 U(유니프로세서) 비트. 게스트가 MPIDR_EL1을 읽으면 vMPIDR로 이 값이 보임.

## `src/arch/armv8/vm.c` — vcpu_arch_reset (L62–83)

```c
62 │ void vcpu_arch_reset(struct vcpu* vcpu, vaddr_t entry)
63 │ {
64*│     memset(&vcpu->regs, 0, sizeof(struct arch_regs));
65 │
66 │     vcpu_subarch_reset(vcpu);
67 │
68*│     vcpu_writepc(vcpu, entry);
69 │
70 │     sysreg_cntvoff_el2_write(0);
71 │
72 │     /**
73 │      *  See ARMv8-A ARM section D1.9.1 for registers that must be in a known state at reset.
74 │      */
75*│     sysreg_sctlr_el1_write(SCTLR_RES1);
76 │     sysreg_cntkctl_el1_write(0);
77 │     sysreg_pmcr_el0_write(0);
78 │
79 │     /**
80 │      *  TODO: ARMv8-A ARM mentions another implementation optional registers that reset to a known
81 │      *  value.
82 │      */
83 │ }
```

**해석**

- **L64** — 저장 컨텍스트(`vcpu->regs`) 전체 zero. run 단계의 `vcpu_arch_entry`가 이 구조체에서 GPR을 복원함.
- **L68** — 게스트 PC = `config.entry`. 첫 eret 때 ELR_EL2로 들어가는 값.
- **L75–77** — SCTLR_EL1 등을 ARM이 정한 리셋 값으로 — 게스트는 '리셋 직후의 진짜 CPU'에서 깨어나는 것과 같은 상태.

---

← [6. B vm_cpu_init](06-b-vm-cpu-init.md) | [목차](README.md) | 다음 → [8. D vm_mem_prot_init](08-d-vm-mem-prot-init.md)
