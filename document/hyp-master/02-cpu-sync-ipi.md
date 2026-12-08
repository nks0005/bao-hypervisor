# 2. cpu_init — 전역 배리어 토큰 + IPI 핸들러 테이블

← [1. boot](01-boot-bss-barrier.md) | [목차](README.md) | 다음 → [3. mem_init](03-memory-pagepool-config.md)

- **주체**: hyp master (일부는 전원 공통)
- **하는 일**: 코어별 `struct cpu` 준비(전원) → `cpu_glb_sync` 배리어 토큰 + IPI 핸들러 테이블 초기화(master) → 첫 전역 배리어
- **코드**: `src/core/cpu.c` L23–44, `src/core/inc/cpu.h` L104–147

---

## 배경 지식 1 — per-cpu 데이터와 `cpu()` 매크로

멀티코어에서 "내 코어의 정보"(id, 메시지 큐, 현재 vCPU…)를 담는 `struct cpu`는 **코어마다 하나**다. 코드 어디서든 `cpu()->id`로 접근하는데, 같은 C 코드가 코어마다 다른 구조체를 가리키는 원리가 아키마다 다르다:

| 아키 | 구현 (`arch/.../profile/cpu.h`) | 원리 |
|------|------|------|
| armv8-a | `return (struct cpu*)BAO_CPU_BASE;` | **같은 가상주소, 다른 물리 페이지**. 각 코어의 stage-1 페이지테이블이 고정 VA `BAO_CPU_BASE`를 자기 cpu private 페이지로 맵핑. VA가 같아도 코어마다 다른 물리 구조체에 닿음 |
| armv8-r | `return (struct cpu*)sysreg_tpidr_el2_read();` | `TPIDR_EL2` 레지스터에 자기 `struct cpu` 주소를 저장해두고 읽기. MPU 아키라 VA 트릭 대신 레지스터 사용 |

어느 쪽이든 호출부는 `cpu()` 하나로 끝난다. 부팅 초기(boot.S에서 스택 설정 시)에 이 포인터/매핑이 준비되기 때문에 `init()`부터는 자유롭게 쓸 수 있다.

## 배경 지식 2 — spinlock

공유 데이터(전역 배리어 토큰, IRQ 비트맵, 콘솔 버퍼…)를 여러 코어가 동시에 고치면 깨진다. **spinlock**은 "잡은 코어만 진입, 나머지는 제자리에서 도는" 최소한의 상호배제다.

```
lock == 0 (풀림) 이면 → 내가 1로 바꾸고(atomic) 진입
lock == 1 (잠김) 이면 → 0이 될 때까지 루프를 돌며(spin) 기다림
```

OS가 없는 EL2 세계에는 "잠들었다가 깨어나는" 뮤텍스/세마포어가 없다. 잠들려면 스케줄러가 필요한데 Bao는 스케줄러가 없는 static partitioning 하이퍼바이저다. 그래서 모든 대기가 **busy-wait(스핀)** 이고, 그래서 lock을 잡고 있는 시간이 짧을수록(= critical section이 작을수록) 좋다.

## 배경 지식 3 — 배리어(barrier): "N명 모일 때까지 멈춤"

부팅 단계는 "master의 초기화가 끝난 뒤에 전원이 진행"해야 하는 구간의 연속이다. 이걸 구현하는 도구가 **배리어**: N명이 전부 도착해야 열리는 문.

Bao의 구현(`cpu.h` L117–131)은 카운터 + 올림(ALIGN) 방식이다:

```
token = { n(목표 인원), count(도착 수), lock, ready }

도착 시:  lock 걸고 count++  →  목표치 = ALIGN(count, n)  // count를 n의 배수로 올림
          예) n=4일 때 1~3명째 도착 → 목표치 4, 4명째 도착 → count==4==목표치
대기:     count < 목표치 동안 스핀
```

이 방식의 특징:

- **재사용 가능**: 4명이 모여 count=4가 되면, 다음 배리어의 목표치는 자연히 8이 된다. 리셋 없이 계속 쓸 수 있어서 `cpu_glb_sync` 하나로 부팅의 모든 전역 배리어를 처리.
- **통신이 아니라 순서 보장**: 배리어는 "모였다"만 알려준다. master가 배리어 전에 쓴 데이터가 secondary에게 **보이는** 것은 fence·spinlock의 release/acquire가 담당(05 문서의 cpu.h 주석 "TODO: no fence/barrier needed?" 참고 — 현재는 fence와 spinlock의 순서 보장에 기대고 있음).
- **`ready` 플래그**: 토큰 자체도 초기화가 필요하다. `cpu_glb_sync`는 `.ready = false`로 시작(cpu.c L12)하고 master의 `cpu_sync_init`이 `ready = true`로 만든다. secondary가 master보다 배리어에 먼저 도착해도 `while (!token->ready)`에서 안전하게 멈춘다.

## 배경 지식 4 — cpu 메시지와 IPI: 코어 간 우편

스케줄러 없는 시스템에서도 코어끼리 부탁할 일이 있다: "저 vCPU 깨워라(PSCI CPU_ON)", "이 vIRQ 주입해라(VGIC IPI)". Bao의 방식:

```
보내는 쪽:   메시지를 상대 코어의 circular queue(링 버퍼)에 push
             → fence_sync_write() (큐 내용이 먼저 보이게)
             → IPI 발사 (SGI 한 방)
받는 쪽:    IPI 핸들러(cpu_msg_handler)가 자기 큐를 비우며 메시지 처리
```

- **circular queue**: 고정 크기 배열 + head/tail 인덱스. push/pop이 O(1), 할당 불필요 — bare-metal에 적합.
- **IPI**(Inter-Processor Interrupt)는 GIC에서 코어→코어로 보내는 인터럽트. GICv3에선 **SGI(0~15번)** 를 쓰고, Arm Bao의 `IPI_CPU_MSG` = **1**(`arch/armv8/inc/arch/interrupts.h` L11) 즉 SGI #1.
- fence가 필수인 이유는 파일 1 배경 지식 4와 동일: 큐에 쓴 내용보다 IPI가 먼저 도착하면 받는 쪽이 빈 큐를 본다.

## 배경 지식 5 — 링커 섹션으로 핸들러 테이블 만들기

cpu.c L36–40의 `_ipi_cpumsg_handlers_id_start/end`는 **변수 선언이 아니라 링커 스크립트가 만드는 섹션 경계 심볼**이다. "이 메시지 ID의 핸들러는 이 함수"라고 선언된 항목들이 컴파일 시 한 섹션에 모이고, 링커가 그 시작/끝 주소를 심볼로 노출한다. 부팅 때 그 구간을 순회하며 ID 테이블을 채우는 것이 L36–40. (init에 필요한 등록을 전역 생성자 없이 — C++도 없는 bare-metal에서 — 수집하는 일반 기법.)

---

## 실제 코드

### cpu_init (cpu.c L23–44)

```c
 23 │ void cpu_init(cpuid_t cpu_id)
 24 │ {
 25*│     cpu()->id = cpu_id;
 26 │     cpu()->handling_msgs = false;
 27 │     cpu()->interface = cpu_if(cpu()->id);
 28 │
 29 │     cpu_arch_init(cpu_id, img_addr);
 30 │
 31*│     CQ_INIT(cpu()->interface, msgs);
 32 │
 33*│     if (cpu_is_master()) {
 34*│         cpu_sync_init(&cpu_glb_sync, platform.cpu_num);
 35 │
 36 │         ipi_cpumsg_handler_num =
 37 │             (size_t)(_ipi_cpumsg_handlers_id_end - _ipi_cpumsg_handlers_id_start);
 38 │         for (size_t i = 0; i < ipi_cpumsg_handler_num; i++) {
 39 │             ((size_t*)_ipi_cpumsg_handlers_id_start)[i] = i;
 40 │         }
 41 │     }
 42 │
 43*│     cpu_sync_barrier(&cpu_glb_sync);
 44 │ }
```

**해석**

- **L25–27(전원)**: 배경 지식 1의 `cpu()`로 자기 구조체에 id·인터페이스 기록. 이후 `cpu()->id == CPU_MASTER` 비교가 가능해짐.
- **L31(전원)**: 배경 지식 4의 circular queue 초기화 — 이 코어의 '받는 편지함'.
- **L34(master)**: `cpu_glb_sync`를 인원 = `platform.cpu_num`(보드의 전체 코어 수)로 초기화. **이 토큰 하나가 mem/gic/interrupts/vmm의 모든 전역 배리어에 재사용된다** — 이후 파일 3~6의 배리어는 전부 이것.
- **L36–40(master)**: 배경 지식 5의 링커 섹션을 순회해 IPI 메시지 핸들러 ID 테이블 채우기.
- **L43**: 첫 전역 배리어. "전원이 struct cpu를 준비했고, master가 토큰·테이블을 만들었다"가 확인돼야 다음(mem_init)으로.

### cpu_sync 구현 (cpu.h L109–147)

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
123*│     while (!token->ready) { }          // 토큰 자체가 준비될 때까지
124 │
125 │     spin_lock(&token->lock);
126*│     token->count++;
127*│     next_count = ALIGN(token->count, token->n);
128 │     spin_unlock(&token->lock);
129 │
130*│     while (token->count < next_count) { }   // 목표 인원까지 스핀
131 │ }
```

`cpu_sync_and_clear_msgs` 변형(L133–147)은 L130의 스핀 구간에서 `cpu_msg_handler()`로 **자기 큐의 메시지를 처리하며 기다리는** 버전 — 부팅 중에도 IPI 메시지가 쌓일 수 있어서 mem/gic 단계의 긴 대기에 사용된다.

### cpu_send_msg (cpu.c L47–56)

```c
 47 │ void cpu_send_msg(cpuid_t trgtcpu, struct cpu_msg* msg)
 48 │ {
 49 │     struct cpuif* trgt_if = cpu_if(trgtcpu);
 50 │     bool ok = trgt_if != NULL && circular_queue_push(&trgt_if->msgs, msg);
 51 │     if (ok) {
 52*│         fence_sync_write();
 53*│         interrupts_cpu_sendipi(trgtcpu);
 54 │     } else {
 55 │         WARNING("Can't add message to target cpu (%lu) interface\n", trgtcpu);
 56 │     }
```

**해석** — 배경 지식 4 그대로: 큐 push → fence → IPI. IPI 번호와 핸들러는 [파일 5](05-interrupts-gic.md)에서 master가 예약한다.

---

## 왜 master만인가 — 이 단계 요약

| 작업 | 1명인 이유 |
|------|-----------|
| `cpu_glb_sync` 초기화 | 전역 토큰 1개. 여럿이 초기화하면 count가 유실되어 배리어가 영구히 안 열릴 수 있음. `ready=false` 시작 + master의 init + L43 배리어로 안전하게 publish |
| IPI 핸들러 테이블 초기화 | 링커 섹션은 전역 1벌. 1명이 채우고 배리어로 공유 |

(반대로 `cpu()->id`·메시지 큐는 코어별 자원이라 전원이 각자 한다 — "전역 1개는 master, 코어별은 전원" 패턴의 첫 사례.)

## 이해 체크

1. `ALIGN(count, n)` 방식이 배리어를 재사용 가능하게 하는 원리는? → 매번 목표치가 n의 다음 배수로 올라가므로 리셋 없이 같은 토큰을 계속 사용 가능.
2. secondary가 L43 배리어에 master보다 먼저 도착하면? → `while (!token->ready)`에서 대기. master의 `cpu_sync_init`이 `ready=true`로 만들 때까지 안전.
3. `cpu_send_msg`에서 큐 push와 IPI 사이에 fence가 없으면? → 받는 코어가 IPI를 받고도 아직 큐 내용을 못 볼 수 있다(파일 1 배경 지식 4).
4. 배리어 자체는 데이터를 전달하나? → 아니다. "모였다"는 순서만 보장. 데이터 가시성은 fence/spinlock의 몫.

---

← [1. boot](01-boot-bss-barrier.md) | [목차](README.md) | 다음 → [3. mem_init — 페이지 풀·config·예약](03-memory-pagepool-config.md)
