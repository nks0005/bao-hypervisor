# 11. vcpu_run → eret

← [10. F regions/dev/ipc](10-f-regions-dev-ipc.md) | [목차](README.md) | 다음 → [12. 게스트 PSCI](12-guest-psci-secondary.md)

- **주체**: 해당 VM 소속 전원
- **요약**: ON 상태 vCPU만 eret로 EL1 진입, 나머지는 powerdown
- **왜 필요한가**: 조립이 끝난 시점에서 hyp의 '준비' 역할은 끝. 이후엔 trap(IRQ/abort/SMC) 때만 EL2로 돌아옴.

**개념 보충**

- `vcpu_run`의 `vcpu_arch_entry` 호출이 실제로는 '레지스터 교체 + eret'. hyp → 게스트 전환에 스케줄러·프로세스 개념이 없고, 레지스터 세트를 바꿔치기하는 게 전부.
- OFF/!active 코어는 저전력 대기. 깨울 때는 스택을 되감아(rewind) `cpu_*_wakeup`으로 들어오므로 대기 함수로 '리턴'하는 경로가 없음.

## `src/core/vm.c` — vcpu_run (L430–441)

```c
430 │ void vcpu_run(struct vcpu* vcpu)
431 │ {
432*│     if (vcpu_arch_is_on(vcpu)) {
433 │         if (vcpu->active) {
434*│             vcpu_arch_entry();
435 │         } else {
436*│             cpu_standby();
437 │         }
438 │     } else {
439*│         cpu_powerdown();
440 │     }
441 │ }
```

**해석**

- **L432** — `vcpu_arch_is_on` = `psci_ctx.state == ON` (C 단계에서 vCPU0만 ON으로 초기화됨).
- **L434** — `vcpu_arch_entry` = 게스트 레지스터 복원 후 eret. 여기서 EL1으로 떨어지고 PC는 C에서 넣은 `config.entry`.
- **L436/439** — standby(빠른 재진입 대기) / powerdown(WFI, PSCI IPI로 깨어남).

## `src/arch/armv8/aarch64/exceptions.S` — vcpu_arch_entry (L87–131)

```asm
 87  │ .global vcpu_arch_entry
 88  │ vcpu_arch_entry:
 89  │     mrs x0, tpidr_el2
 90  │
 91  │     #ifdef MEM_PROT_MPU
 92  │     ldr x1, [x0, #CPU_VCPU_OFF]
 93  │     ldr x1, [x1, #VCPU_ARCH_MASK_OFF]
 94  │
 95  │     mov x2, #CPU_ARCH_PROFILE_MPU_LOCKED_OFF
 96  │     add x2, x2, x0
 97  │     ldr x2, [x2]
 98  │
 99  │     orr x1, x1, x2
100  │
101  │     msr prenr_el2, x1
102  │     #endif /* MEM_PROT_MPU */
103  │
104  │     /* SP를 vcpu->regs로 두고 저장해 둔 게스트 컨텍스트 복원 */
105*│     ldr x0, [x0, #CPU_VCPU_OFF]
106*│     add x0, x0, #VCPU_REGS_OFF
107*│     mov sp, x0
108  │
109*│     ldp x0, x1, [sp, #(8*31)]
110*│     msr ELR_EL2, x0
111*│     msr SPSR_EL2, x1
112  │
113  │     ldp x0, x1,   [sp, #(8*0)]
114  │     ldp x2, x3,   [sp, #(8*2)]
115  │     ldp x4, x5,   [sp, #(8*4)]
116  │     ldp x6, x7,   [sp, #(8*6)]
117  │     ldp x8, x9,   [sp, #(8*8)]
118  │     ldp x10, x11, [sp, #(8*10)]
119  │     ldp x12, x13, [sp, #(8*12)]
120  │     ldp x14, x15, [sp, #(8*14)]
121  │     ldp x16, x17, [sp, #(8*16)]
122  │     ldp x18, x19, [sp, #(8*18)]
123  │     ldp x20, x21, [sp, #(8*20)]
124  │     ldp x22, x23, [sp, #(8*22)]
125  │     ldp x24, x25, [sp, #(8*24)]
126  │     ldp x26, x27, [sp, #(8*26)]
127  │     ldp x28, x29, [sp, #(8*28)]
128  │     ldr x30,      [sp, #(8*30)]
129  │
130*│     eret
131  │     b   .
```

**해석**

- **L89** — `tpidr_el2` = 현재 코어의 `struct cpu*` (boot·cpu_init에서 설정).
- **L105–107** — sp를 `vcpu->regs`로 교체 — 저장 컨텍스트를 스택처럼 pop해서 복원하기 위함.
- **L109–111** — `ELR_EL2`(게스트 PC)·`SPSR_EL2`(게스트 모드) 복원. 최초엔 C 단계의 reset 값 = `config.entry`.
- **L113–128** — GPR x0–x30 복원. (MPU 빌드가 아니면 L91–102는 컴파일에서 빠짐)
- **L130** — `eret` 한 명령이 EL2→EL1 전환의 전부. L131은 도달 불가.

## `src/core/cpu.c` — cpu_standby / cpu_powerdown (L75–95)

```c
75 │ void cpu_standby(void)
76 │ {
77*│     cpu_arch_standby();
78 │
79 │     /**
80 │      * Should not return here. cpu should "wake up" from standby in cpu_standby_wakeup with a
81 │      * rewinded stack.
82 │      */
83 │     ERROR("Spurious standby wake up\n");
84 │ }
85 │
86 │ void cpu_powerdown(void)
87 │ {
88*│     cpu_arch_powerdown();
89 │
90 │     /**
91 │      * Should not return here. cpu should "wake up" from powerdown in cpu_powerdown_wakeup with a
92 │      * rewinded stack.
93 │      */
94 │     ERROR("Spurious powerdown wake up\n");
95 │ }
```

**해석**

- **L77/88** — 아키별 저전력 진입. `vcpu_run`에서 OFF 또는 !active인 코어의 대기소.
- **L80–81/91–92** — '여기로 리턴하면 안 됨': 깨어날 때는 스택을 되감아 `cpu_standby_wakeup` / `cpu_powerdown_wakeup`으로 재진입. 그래서 아래 ERROR는 spurious.

---

← [10. F regions/dev/ipc](10-f-regions-dev-ipc.md) | [목차](README.md) | 다음 → [12. 게스트 PSCI](12-guest-psci-secondary.md)
