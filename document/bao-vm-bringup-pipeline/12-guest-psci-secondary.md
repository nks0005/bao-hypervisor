# 12. 게스트 BSP → PSCI secondary

← [11. vcpu_run](11-vcpu-run-eret.md) | [목차](README.md)

- **주체**: 게스트 OS
- **요약**: vCPU0가 부팅하고, PSCI CPU_ON(SMC)으로 secondary를 깨움
- **왜 필요한가**: Bao는 하드웨어 부팅 시퀀스를 그대로 재현 — SMP 시작은 hyp이 아니라 게스트 OS 책임. 게스트는 DT로 CPU 수·GIC를 탐색할 뿐 config를 직접 읽지 않음.

**개념 보충**

- PSCI = 게스트가 SMC로 부르는 전원 관리 표준 ABI(CPU_ON/CPU_OFF/CPU_SUSPEND …). 게스트의 SMC는 EL2로 trap되고, Bao의 `psci.c`가 펌웨어인 척 응답.
- ON_PENDING → ON 전환은 '요청받은 pCPU 자신'이 IPI를 받고 나서 함(L126–127의 `cpu_send_msg` → 상대 코어의 `psci_wake_from_off`).

## `src/arch/armv8/psci.c` — psci_cpu_on_handler (L99–136)

```c
 99  │ static int32_t psci_cpu_on_handler(unsigned long target_cpu, unsigned long entrypoint,
100  │     unsigned long context_id)
101  │ {
102  │     int32_t ret;
103  │     struct vm* vm = cpu()->vcpu->vm;
104*│     struct vcpu* target_vcpu = vm_get_vcpu_by_mpidr(vm, target_cpu);
105  │
106  │     if (target_vcpu != NULL) {
107  │         bool already_on = true;
108  │         spin_lock(&target_vcpu->arch.psci_ctx.lock);
109*│         if (target_vcpu->arch.psci_ctx.state == OFF) {
110*│             target_vcpu->arch.psci_ctx.state = ON_PENDING;
111*│             target_vcpu->arch.psci_ctx.entrypoint = entrypoint;
112*│             target_vcpu->arch.psci_ctx.context_id = context_id;
113*│             fence_sync_write();
114  │             already_on = false;
115  │         }
116  │         spin_unlock(&target_vcpu->arch.psci_ctx.lock);
117  │
118  │         if (already_on) {
119  │             return PSCI_E_ALREADY_ON;
120  │         }
121  │
122*│         cpuid_t pcpuid = vm_translate_to_pcpuid(vm, target_vcpu->id);
123  │         if (pcpuid == INVALID_CPUID) {
124  │             ret = PSCI_E_INVALID_PARAMS;
125  │         } else {
126*│             struct cpu_msg msg = { (uint32_t)PSCI_CPUMSG_ID, PSCI_MSG_ON, 0 };
127*│             cpu_send_msg(pcpuid, &msg);
128  │             ret = PSCI_E_SUCCESS;
129  │         }
130  │
131  │     } else {
132  │         ret = PSCI_E_INVALID_PARAMS;
133  │     }
134  │
135  │     return ret;
136  │ }
```

**해석**

- **L104** — 게스트가 SMC로 넘긴 MPIDR로 어느 vCPU를 켤지 찾음 (C 단계의 vMPIDR 덕분에 매칭됨).
- **L109–113** — OFF면 ON_PENDING + 엔트리포인트/컨텍스트 저장. 이 시점엔 아직 실행 안 함 — '예약'만.
- **L122–127** — vCPU ID → 물리 코어 변환 후 그 pCPU에 IPI(PSCI_MSG_ON) 발송.

## `src/arch/armv8/psci.c` — psci_wake_from_off (L22–36)

```c
22 │ void psci_wake_from_off(void)
23 │ {
24 │     if (cpu()->vcpu == NULL) {
25 │         return;
26 │     }
27 │
28 │     /* update vcpu()->psci_ctx */
29 │     spin_lock(&cpu()->vcpu->arch.psci_ctx.lock);
30*│     if (cpu()->vcpu->arch.psci_ctx.state == ON_PENDING) {
31*│         vcpu_arch_reset(cpu()->vcpu, cpu()->vcpu->arch.psci_ctx.entrypoint);
32*│         cpu()->vcpu->arch.psci_ctx.state = ON;
33*│         vcpu_writereg(cpu()->vcpu, 0, cpu()->vcpu->arch.psci_ctx.context_id);
34 │     }
35 │     spin_unlock(&cpu()->vcpu->arch.psci_ctx.lock);
36 │ }
```

**해석**

- **호출자** — IPI를 받은 pCPU의 `cpu_msg_handler` → `psci_cpumsg_handler`가 이 함수를 부름.
- **L31–33** — 저장해 둔 entrypoint로 vCPU 리셋 + ON 전환 + x0=context_id. 이제 `vcpu_run`의 L432 검사를 통과해서 eret → 게스트 secondary 시작.

## `src/arch/armv8/vm.c` — vm_get_vcpu_by_mpidr (L22–32)

```c
22 │ struct vcpu* vm_get_vcpu_by_mpidr(struct vm* vm, unsigned long mpidr)
23 │ {
24*│     for (cpuid_t vcpuid = 0; vcpuid < vm->cpu_num; vcpuid++) {
25 │         struct vcpu* vcpu = vm_get_vcpu(vm, vcpuid);
26*│         if ((vcpu->arch.vmpidr & MPIDR_AFF_MSK) == (mpidr & MPIDR_AFF_MSK)) {
27 │             return vcpu;
28 │         }
29 │     }
30 │
31 │     return NULL;
32 │ }
```

**해석**

- **L24–29** — VM 안 전 vCPU를 순회하며 vmpidr 비교(aff 비트만).
- **L26** — C 단계에서 써둔 vmpidr 덕분에, 게스트가 'CPU #1 켜줘'라고 보낸 MPIDR이 정확히 vCPU1과 매칭.

---

← [11. vcpu_run](11-vcpu-run-eret.md) | [목차](README.md)
