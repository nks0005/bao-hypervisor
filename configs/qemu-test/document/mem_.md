# `mem_init` — 흐름 + 배경

> **Claim:** `mem_init`은 (1) 전원 hyp AS 연결 → (2) master가 물리 페이지 장부·config·예약 → (3) barrier로 합류 → (4) (옵션) 컬러링·추가 pool → (5) 다시 barrier.  
> **목표:** 세부 PTE보다 **왜 이 순서인지** 잡기.

코드: `src/core/mem.c` `mem_init` · `mmu/mem.c` `mem_prot_init` · `config.c` · `cache.c`  
연결: [summary.md](summary.md) · [cpu_wake.md](cpu_wake.md) · [linker_addr.md](linker_addr.md)

---

## 0. 30초 전체 흐름

```text
모든 코어
  │  mem_prot_init()          ← boot PT → cpu()->as 등록
  │
master만 ─────────────────────┐
  │  cache_enumerate          │ 캐시 정보 (color용)
  │  mem_setup_root_pool      │ DRAM → page_pool 장부
  │  page_pool_list 등록      │
  │  config_init              │ VM load_addr → 실제 PA
  │  reserve                  │ 이미 쓴 칸 used
  └───────────────────────────┘
  │
모든 코어  barrier #1         ← 장부 준비 완료 합류
  │
(옵션) color hyp              ← qemu-test에선 보통 skip
  │
master만  추가 pool + check
  │
모든 코어  barrier #2         ← 메모리 관리 개장 완료
  │
  ▼
init 다음: console / GIC / vmm …
```

한 줄: **번역 핸들 연결 → 물리 재고 장부 개장 → 전 코어 합류.**

---

## 1. 배경 지식 (흐름용)

### 1.1 bare-metal이라 장부가 필요함

OS/`malloc`이 없다. 보드 RAM 범위는 `platform.regions`에 이미 적혀 있고, hyp가 **page_pool(비트맵 장부)** 로 “이 페이지 free/used”를 직접 관리한다.

```text
platform.regions[i]  (예: QEMU 0x40000000 크기 4G)
        │
        ▼
page_pool { base, num_pages, bitmap[], free, … }
        │
        ▼  mem_alloc_ppages()
이후 stage-2 PT, VM 구조체, shmem … 페이지 공급
```

### 1.2 AS vs page_pool (두 트랙)

| | **AS (`cpu()->as`)** | **page_pool** |
|---|---|---|
| 질문 | VA→PA **어떻게 보나** | 이 PA 페이지 **누가 가져가나** |
| HW | `TTBR0_EL2` | 없음 (순수 SW 장부) |
| 주체 | 전원 각각 hyp AS | master가 만들어 공유 |

둘 다 “메모리”지만 **번역**과 **재고**는 다르다.

### 1.3 Hyp VA / Guest 경로 (혼동 금지)

```text
지금 mem_init의 AS_HYP:
  Hyp VA ──(TTBR0_EL2)──► Host PA

나중에 VM:
  GVA ──S1(guest)──► IPA ──S2(vm->as)──► Host PA
```

`mem_prot_init`의 AS는 **게스트 격리용이 아님**. hyp가 자기 코드·UART·GIC를 쓰기 위한 맵 핸들.

### 1.4 boot이 이미 한 일 → mem_prot는 “등록”

```text
boot (armv8-a/.../boot.S):
  공유 hyp 이미지 맵 + per-CPU [struct cpu | PT]
  TTBR0_EL2 = 이 코어 root PT
  MMU ON

mem_prot_init:
  root_pt = cpu() 바로 뒤
  as_init(&cpu()->as, AS_HYP, root_pt, …)
  → TTBR이 가리키던 PT를 구조체에 미러링
```

TTBR만으로는 `mem_map` API를 못 돌리니 **구조체 핸들**이 필요하다.

### 1.5 예약(reserve) — “거기는 이미 누가 산다”

풀을 열면 처음엔 거의 free. 그런데 그 안엔 이미 hyp 이미지·per-CPU 슬롯·(곧) VM 이미지가 앉아 있다. free로 두면 다음 할당이 **그걸 덮어쓴다**.  
→ bitmap에서 미리 **used**.

### 1.6 config / img_addr

config 안 VM `load_addr`는 링크 때 VA 기준일 수 있다.  
`config_init` → `load_addr - BAO_VAS_BASE + img_addr` 로 **실제 PA**로 고친다. ([linker_addr.md](linker_addr.md))

### 1.7 color (패스 가능)

캐시 set을 색으로 나눠 hyp/VM 간섭을 줄이는 **옵션**. CPU 구분이 아님.  
`all_clrs(hyp.colors)`면 `mem_color_hypervisor` skip (qemu-test 흔한 경우).

### 1.8 barrier + IPI msg

`cpu_sync_and_clear_msgs`: 전원 rendezvous + 대기 중 IPI 메시지 처리.  
master가 공유 구조를 끝낸 뒤 secondary가 같은 세상을 보게 함.

---

## 2. 코드 구간별 (자세하되 흐름)

### 2.1 전원 — `mem_prot_init`

```c
mem_prot_init();  // mmu/mem.c
// root_pt = ALIGN(cpu() + sizeof(cpu), PAGE_SIZE)
// as_init(&cpu()->as, AS_HYP, root_pt, config.hyp.colors)
```

| 이해 | boot PT를 `cpu()->as`에 **연결**. 새 PT 할당 아님 |
|---|---|

### 2.2 master — root pool + config + reserve

```c
cache_enumerate();                    // 캐시 기하 → COLOR_NUM 등
mem_setup_root_pool(&root_mem_region);
  // img_addr가 들어 있는 platform region 찾기
  // pp_root_init: bitmap + hyp/cpu 영역 예약
list_init(&page_pool_list);
list_push(..., &root_mem_region->page_pool.node);

config_init();                        // VM load_addr → PA
mem_init_reserved();                  // reserved 플래그 초기화
mem_reserve_physical_memory(pool);    // VM 이미지·place_phys·shmem used
```

qemu virt: region 하나(큰 DRAM) → 그게 root pool.

### 2.3 전원 — barrier #1

```c
cpu_sync_and_clear_msgs(&cpu_glb_sync);
```

secondary: master 장부/config이 publish될 때까지 합류.

### 2.4 (옵션) color + master 추가 pool

```c
if (!all_clrs(config.hyp.colors))
    mem_color_hypervisor(...);     // 보통 skip

mem_create_ppools(root);           // region이 더 있으면 추가 pool
mem_check_reserved();              // 예약 누락이면 ERROR
```

qemu-test region 1개면 추가 pool은 거의 no-op에 가깝다.

### 2.5 전원 — barrier #2

메모리 관리 “개장” 완료. 이후 `console_init` 등이 `mem_alloc_map_dev(&cpu()->as, …)` / `mem_alloc_ppages` 사용 가능.

---

## 3. 왜 이 순서인가

| 순서 | 이유 |
|---|---|
| AS 먼저 | 이후 C가 map/alloc API 쓰려면 핸들 필요 |
| pool·reserve | 할당 열기 **전**에 이미 앉은 자리 보호 |
| config PA 보정 | reserve할 때 **올바른 PA**로 used 표시 |
| barrier | 공유 장부를 secondary와 동기화 |
| console 등은 그 다음 | UART map = AS + (필요 시) pool 사용 |

---

## 4. qemu-test에서 보이는 것

```text
[init] 2 mem_init
[sync] cpu_glb@mem_init#1 enter/leave
[sync] cpu_glb@mem_init#2 enter/leave
```

color 로그는 보통 없음. 실패 시: root region 못 찾음 / reserve 누락 → `ERROR`.

---

## 5. Self-check

1. AS와 page_pool 차이는?  
2. `mem_prot_init`이 “페이지 새로 할당”인가?  
3. reserve를 안 하면?  
4. color는 CPU 구분인가?  
5. barrier가 두 번인 대략적 이유는?

<details><summary>답</summary>

1. **번역 핸들 vs 물리 재고 장부**  
2. **아님.** boot PT를 `cpu()->as`에 연결  
3. 이미지 앉은 페이지를 다른 용도로 **재할당·덮어쓸 수 있음**  
4. **아님.** 캐시 set 파티션  
5. **#1** 장부/config 합류, **#2** 추가 pool·검증까지 끝난 뒤 개장 합류

</details>

---

## 6. 재방문

- **기억:** AS 연결 → master 장부·예약 → barrier → (color/추가 pool) → barrier → console/vmm  
- **배경 키워드:** bare-metal pool, reserve, img_addr 보정, TTBR 미러링, color≠cpu  
- **다음 init:** `platform_init` → `console_init` (UART를 `cpu()->as`에 map)
