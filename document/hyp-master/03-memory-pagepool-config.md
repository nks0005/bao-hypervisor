# 3. mem_init — 페이지 풀 · config · 예약 · 캐시 컬러링

← [2. cpu_init](02-cpu-sync-ipi.md) | [목차](README.md) | 다음 → [4. platform/console](04-platform-console-uart.md)

- **주체**: hyp master (두 개의 master 블록 + 배리어 2개)
- **하는 일**: 캐시 탐색 → 루트 페이지 풀 → config 로딩·주소 보정 → 예약 → (컬러링) → 추가 풀 → 검증
- **코드**: `src/core/mem.c` L564–606 + 하위 함수들, `src/core/config.c`, `src/core/cache.c`, `src/core/mmu/mem.c`

---

## 배경 지식 1 — 주소와 MMU, 그리고 stage-1 / stage-2

가상화 시스템에는 주소가 3층으로 존재한다:

```
게스트 앱이 보는 주소 (GVA) ──stage-1──► 게스트 물리 = IPA ──stage-2──► 진짜 물리주소 (PA)
              (게스트 OS의 페이지테이블)        (하이퍼바이저의 페이지테이블)
```

| 용어 | 의미 | Bao에서 |
|------|------|---------|
| stage-1 | VA→IPA. 게스트 OS가 관리 | hyp 자신도 VA를 쓰므로 hyp용 stage-1 테이블이 있음(`AS_HYP`, 이 파일의 `mem_prot_init`이 코어별로 생성) |
| stage-2 | IPA→PA. 하이퍼바이저가 관리, **격리의 본체** | VM마다 하나(`AS_VM`). VM master가 D 단계에서 만들고 F 단계에서 채움 ([pipeline 08](../bao-vm-bringup-pipeline/08-d-vm-mem-prot-init.md), [10](../bao-vm-bringup-pipeline/10-f-regions-dev-ipc.md)) |
| 페이지 | 변환·할당의 최소 단위. 4KiB | Bao의 모든 메모리 할당은 페이지 단위 |

**중요한 사실 하나**: stage-2는 게스트(EL1/EL0)의 접근에만 적용된다. EL2에서 실행 중인 hyp 자신의 load/store는 stage-2를 타지 않는다 — 그래서 hyp가 VM의 페이지테이블·구조체를 직접 만질 수 있다.

## 배경 지식 2 — 왜 '페이지 풀'인가 (malloc이 없는 세계)

Linux에선 메모리 할당이 커널 buddy allocator → libc malloc으로 이어지지만, Bao는 bare-metal이라 그런 인프라가 없다. 그리고 static partitioning 철학상 **동적 할당을 최소화**하고 부팅 때 거의 다 확정한다. 그래서 등장하는 것이 `struct page_pool`:

```
platform.regions[] (보드의 물리 RAM 구간들, 플랫폼 설명에 고정)
        │
        ▼  각 region을 페이지 풀로 변환
┌─────────────────────────────┐
│ page_pool = { base,         │   풀 1개 = 연속된 물리 페이지 N장
│               num_pages,    │   비트맵: 페이지마다 1bit (0=free, 1=used)
│               free, last,   │   free: 남은 장수, last: 마지막 할당 위치(탐색 힌트)
│               bitmap[] }    │
└─────────────────────────────┘
        │  mem_alloc_page(n) → 비트맵에서 free 구간을 찾아 used로 표시
        ▼
stage-2 테이블, VM 구조체, shmem, 컬러 페이지 … 모든 동적 메모리의 공급원
```

- 비트맵 자체도 풀 안의 메모리에 둔다(닭과 달걀은 루트 풀 초기화가 해결).
- free 구간은 "몇 페이지 연속인지"가 중요(stage-2 테이블 등은 연속 물리 페이지가 필요). `pp_alloc`이 연속 구간을 탐색.

## 배경 지식 3 — 링커 심볼과 재배치: BAO_VAS_BASE vs img_addr

Bao 이미지(하이퍼바이저 바이너리 + config blob + VM 이미지들)는 **링크타임 주소**(BAO_VAS_BASE 기준의 가상주소)로 링크된다. 하지만 부트로더(QEMU의 `-kernel`, TF-A 등)가 이 이미지를 **실제 어느 물리주소에 올리느냐**는 실행 시점에 결정된다.

```
링크타임 VA (파일 속 주소)          실제 로드 PA (메모리 상 위치)
0x???????? (BAO_VAS_BASE 기준)  →   img_addr (부트 로더가 올린 곳)

변환 공식:  실제 주소 = 링크 주소 - BAO_VAS_BASE + img_addr
```

링커 심볼들(`_image_start`, `_image_end`, `_bss_start`…)은 링크타임 값이라, 이미지의 **실제** 위치를 다루는 코드는 이 변환이 필요하다. `config_adjust_vm_image_addr`(아래 코드 3-4)이 VM 이미지의 `load_addr`에 딱 이 변환을 적용한다.

## 배경 지식 4 — config blob: VM 설계도는 이미지 안에 있다

Bao는 런타임 설정 파일이 없다. VM 구성(개수, cpu_affinity, 메모리 region, 디바이스, IRQ, shmem…)을 컴파일 타임에 만들어 hyp 이미지에 링크한다 — 이것이 `config` 전역 구조체.

```c
config.vmlist[i] = {
    .cpu_affinity = 0b0011,        // 이 VM은 물리 cpu0, cpu1 소속
    .platform.cpu_num = 2,
    .platform.regions[] = {...},   // 게스트 RAM (IPA base, 크기, place_phys/phys)
    .platform.devs[] = {...},      // pass-through 디바이스 + IRQ
    .image = {...},                // 게스트 바이너리 위치·크기
    ...
}
config.shmemlist[] = {...}         // VM 간 공유 메모리
```

읽기만 하면 되지만 **한 군데만 고친다**: VM 이미지의 `load_addr`(배경 지식 3의 재배치). 그래서 master가 단 한 번 수정하고 배리어로 publish한다.

## 배경 지식 5 — 예약(reserve)의 의미: "거기는 이미 누가 산다"

페이지 풀은 region 전체를 free로 시작한다. 하지만 그 안에는 이미 주인이 있다:

```
풀 region 내부:
[ hyp 이미지 ][ cpu private 영역들 ][ VM0 이미지 ][ VM1 이미지 ] ... (나머지 free)
```

이미지들이 올라와 있는 물리 페이지를 free로 둔 채 할당을 열면, `mem_alloc_page`가 VM 이미지 위를 뜯어다 stage-2 테이블 등으로 써버린다. 그래서 개장 전에 **사용 중인 구간을 비트맵에서 미리 used로 표시** — 이것이 예약(`mem_reserve_*`). 예약했는지는 `reserved` 플래그로 추적하고, 마지막에 `mem_check_reserved`가 전부 검증한다.

- 규칙 하나: VM 이미지가 **자기 VM의 `place_phys` region 안에 완전히 포함**되면, 그 region을 예약할 때 같이 커버되므로 이미지 예약을 **생략하고 플래그만 true**(이중 예약 방지, mem.c L334–338).

## 배경 지식 6 — 캐시와 캐시 컬러링

**캐시 기초**: 코어와 DRAM 사이의 빠른 SRAM. 계층(L1→L2→…), 단위는 **캐시 라인**(통상 64B). set-associative 구조라 물리주소의 일부 비트가 "어느 set에 들어가는가"(index)를 정하고, 같은 set에는 way(열) 수만큼만 동시에 담긴다.

```
물리주소 = [ tag | set index | 라인 내 offset ]
                         │
        같은 set index를 가진 주소들은 way 개수를 초과해 공존 불가 → 축출(eviction)
```

**캐시 컬러링(coloring)**: set index 비트를 "색깔"로 쪼개, VM/hyp마다 쓸 수 있는 색을 배정하는 소프트웨어 파티셔닝. 같은 색을 배정받은 페이지끼리만 set을 공유하므로 **캐시를 통한 간섭을 제한**할 수 있다(실시간 시스템의 WCET 보장이 목적).

- `cache_enumerate`가 읽는 `CLIDR/CCSIDR` 계열 레지스터로 캐시 크기·way 수를 알아내 색 개수를 계산.
- Bao는 `config.hyp.colors`에 hyp 전용 색을 지정할 수 있고, 설정돼 있으면 hyp 이미지를 **해당 색의 물리 페이지로 통째로 옮기는** 재배치(`mem_color_hypervisor`)를 한다.
- 캐시 조작 두 가지 — **invalidate**(라인 버리기: 다음 접근 시 메모리에서 새로)와 **clean**(더티 라인을 메모리에 쓰기). 부팅의 무효화(boot.S), 컬러 복사 후 flush(mmu/mem.c)에서 각각 등장. **PoC**(Point of Coherency, 모든 observer가 같은 데이터를 보는 지점, 통상 DRAM)까지 clean해야 다른 엔진(명령 fetch, DMA)이 새 데이터를 본다.

---

## 실제 코드

### 골격 — mem_init (mem.c L564–606)

```c
564 │ void mem_init(void)
565 │ {
566 │     mem_prot_init();        // 전원: 코어별 hyp 주소공간(AS_HYP) 생성
567 │
568 │     static struct mem_region* root_mem_region = NULL;
569 │
570*│     if (cpu_is_master()) {
571*│         cache_enumerate();                          // → 3-1
572*│         if (!mem_setup_root_pool(&root_mem_region)) // → 3-2
574 │             ERROR("couldn't not initialize root pool\n");
578*│         list_init(&page_pool_list);                 // → 3-3
579*│         list_push(&page_pool_list, &(root_mem_region->page_pool.node));
581*│         config_init();                              // → 3-4
583*│         mem_init_reserved();                        // → 3-5
585*│         mem_reserve_physical_memory(&root_mem_region->page_pool);  // → 3-6
586 │     }
587*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);         // ← 배리어 ①
589*│     if (!all_clrs(config.hyp.colors))
591*│         mem_color_hypervisor(img_addr, root_mem_region);           // → 3-8
593*│     if (cpu_is_master()) {
595*│         if (!mem_create_ppools(root_mem_region))    // → 3-9
596 │             ERROR("couldn't create additional page pools\n");
599*│         if (!mem_check_reserved())                  // → 3-10
600 │             ERROR("Failed to reserved static allocated memory\n");
602 │     }
604 │     /* Wait for master core to initialize memory management */
605*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);         // ← 배리어 ②
606 │ }
```

### 3-1. cache_enumerate (cache.c L45–49)

```c
 45 │ void cache_enumerate(void)
 46 │ {
 47 │     cache_arch_enumerate(&cache_dscr);   // CLIDR/CCSIDR 읽어 캐시 기하 기록
 48 │     cache_calc_colors(&cache_dscr, PAGE_SIZE);  // 크기/way → 컬러 수 계산
 49 │ }
```

### 3-2. 루트 풀: mem_find_root_region + pp_root_init

```c
478*│ is_in_rgn = range_in_range(root_base_addr, root_mem_size, region->base, region->size);
```
(mem.c L464–488) — `platform.regions[]` 중 **hyp 이미지(`_image_start~_image_end`)를 통째로 포함하는** region을 루트로 선택. 루트가 특별한 이유: 비트맵 등 부트스트랩 데이터를 담을 '활동 본부'가 이미지 옆에 있어야 하기 때문.

```c
257 │ static bool pp_root_init(struct mem_region* root_region)
258 │ {
260*│     root_pool->base = ALIGN(root_region->base, PAGE_SIZE);
261*│     root_pool->num_pages = root_region->size / PAGE_SIZE;
263*│     root_pool->free = root_pool->num_pages;
265*│     if (!root_pool_set_up_bitmap(root_pool))   // 비트맵 설치
268*│     if (!pp_root_reserve_hyp_mem(root_pool))   // hyp 이미지·cpu private 선점 제외
272*│     root_pool->last = 0;
273 │     return true;
274 │ }
```

### 3-3. page_pool_list 등록 (L578–579)

전역 리스트를 만들고 루트 풀을 첫 노드로. 이후 `mem_alloc_ppages`(L549–562)는 이 리스트를 순회하며 여유 있는 풀에서 할당 → 3-9의 추가 풀이 같은 리스트에 붙는다.

### 3-4. config_init — 주소 보정 (config.c L7–23)

```c
  7 │ static void config_adjust_vm_image_addr(void)
  8 │ {
 10 │     for (size_t i = 0; i < config.vmlist_size; i++) {
 11 │         if (!vm_config->image.separately_loaded) {
 12*│             vm_config->image.load_addr = (vm_config->image.load_addr - BAO_VAS_BASE) + img_addr;
 13 │         }
 14 │     }
 15 │ }
...
 20 │ void config_init(void)
 21 │ {
 21 │     config_adjust_vm_image_addr();
 22 │     config_mem_prot_init();   // weak hook (기본 no-op)
 23 │ }
```

**해석** — 배경 지식 3의 변환 공식을 모든 VM 이미지에 적용. 이 시점 이후 `config`의 주소는 전부 **실제 물리주소**. `separately_loaded`(별도 로더가 올린 이미지)는 변환 제외.

### 3-5. mem_init_reserved (mem.c L319–357) — 플래그 리셋

```c
325 │     for (size_t i = 0; i < config.vmlist_size; i++) {
334*│         if (mem_vm_img_in_phys_rgn(vm_cfg)) {
335*│             vm_cfg->image.reserved = true;    // region 예약에 위임
336 │         } else {
337*│             vm_cfg->image.reserved = false;   // 3-6에서 따로 예약 필요
338 │         }
...
345*│             if (reg->place_phys)  reg->reserved = false;
353*│         if (shmem->place_phys)    shmem->reserved = false;
```

배경 지식 5의 '위임 규칙' 구현. `place_phys` = config가 물리주소를 지정한 영역(pass-through RAM 등) → 그 주소를 예약해야 하므로 false로 두고 3-6에서 처리.

### 3-6. mem_reserve_physical_memory (mem.c L399–443) — 실제 예약

```c
406 │     for (size_t i = 0; i < config.vmlist_size; i++) {
409*│         struct ppages ppages = mem_ppages_get(vm_cfg->image.load_addr, n_pg);
411*│         if (!vm_cfg->image.reserved && mem_reserve_ppool_ppages(pool, &ppages))
412*│             vm_cfg->image.reserved = true;
...
422*│             if (reg->place_phys && !reg->reserved) { ... mem_reserve_ppool_ppages ... }
...
434*│         if (shmem->place_phys && !shmem->reserved) {
437*│                 shmem->reserved = true;
438*│                 shmem->phys = ppages.base;
```

세 루프가 각각 VM 이미지 / place_phys region / place_phys shmem을 풀 비트맵에서 used로 마킹하고 플래그를 true로.

### 3-7. 배리어 ① (L588)

"풀 골격 + config + 예약" 완료를 전원에게 publish. 이 아래부터 secondary도 `mem_alloc_page`를 호출하므로(컬러링 설치, GIC 맵 등) 필수.

### 3-8. mem_color_hypervisor (조건부) — mmu/mem.c L838–935

배경 지식 6의 재배치. 핵심만:

```c
838*│     if (cpu_is_master()) {
839*│         image_cpy = alloc_space(image_size, &p_image);       // 컬러 페이지 확보
850*│         mem_map(&cpu_new->as, va, &p_image, ...);
851*│         shared_pte = pte_addr(pt_get_pte(...));              // PTE 물리주소 publish
852 │     } else {
856*│         while (shared_pte == 0) { }                          // others: 대기 후
857*│         pte_set(image_pte, (paddr_t)shared_pte, ...);        // 같은 PT subtree를 가리키게 설치
...
879*│         memcpy(image_cpy, &_image_start, image_size);        // 이미지 통째 복사
888*│         cache_flush_range((vaddr_t)image_cpy, image_size);   // PoC까지 clean
...
909*│     if (cpu_is_master()) {
910*│         cpu_sync_init(&cpu_glb_sync, platform.cpu_num);      // ★ 토큰 재초기화
911*│         shared_pte = 0;
...
923*│     if (cpu_is_master()) {
928*│         memset(...); mem_unmap(..., MEM_FREE_PAGES);         // 원본(무컬러) 페이지 클리어·반환
```

**왜 특수한가**:
- 이미지 안에는 **페이지 풀 비트맵과 `cpu_glb_sync` 토큰 자신**도 있다. 통째 복사하면 새 쪽의 토큰은 불일치 상태라 배리어를 못 쓴다 → L909–914는 `shared_pte` 정적 변수를 신호 대용으로 쓰는 예외 구간(파일 1 배경 지식 4의 변형).
- L879 복사는 "마지막 물리 할당 이후"여야 비트맵이 최종 상태로 복사된다 — 코드 주석(L862–878)이 이 순서 이유를 길게 설명.
- 컬러링 미설정 시 이 절 전체 스킵(기본 weak 구현은 WARNING만, mem.c L500–508).

### 3-9. mem_create_ppools (mem.c L445–462)

```c
447 │     for (size_t i = 0; i < platform.region_num; i++) {
448*│         if (&platform.regions[i] != root_mem_region) {
452*│                 if (!pp_init(pool, reg->base, reg->size))   // 일반 풀 생성
455*│                 mem_reserve_physical_memory(pool);          // 이 풀 기준 예약도
456*│                 list_push(&page_pool_list, &pool->node);    // 리스트에 추가
```

### 3-10. mem_check_reserved (mem.c L359–397) — 최종 검증

3-5/3-6에서 true가 됐어야 할 것들(모든 VM 이미지, 모든 place_phys region·shmem)을 다시 순회. 하나라도 false면 `ERROR` — 예를 들어 config가 지정한 이미지 주소가 어느 풀에도 속하지 않는 실수를 부팅에서 즉시 검출.

### 3-11. 배리어 ② (L605)

주석 그대로 "master의 메모리 관리 초기화 대기". 이후 전원이 페이지 할당 가능.

---

## 왜 master만인가 — 이 단계 요약

| 작업 | 1명인 이유 |
|------|-----------|
| 루트/추가 페이지 풀 | 비트맵·`page_pool_list`는 전역 1벌. 중간 상태를 others가 보면 할당이 엉킴 |
| config 주소 보정 | 전역 config를 in-place 수정 → 읽는 쪽 전원과 배리어로 격리 |
| 예약 | 할당 개장 전 마킹. 1명이 순서대로(이미지→region→shmem) 처리하고 검증 |
| 컬러 복사 | 이미지는 1벌만 복사하고 PTE만 공유. 복사에 토큰 자신이 포함돼 특수 처리까지 필요 |

반대로 `mem_prot_init`(L566)은 **코어별** hyp 주소공간 생성이라 if 밖에서 전원이 실행 — "전역 1개는 master, 코어별은 전원" 패턴 재등장.

## 이해 체크

1. VM 이미지를 예약하지 않으면 어떤 일이 생기나? → `mem_alloc_page`가 이미지의 물리 페이지를 뜯어다 써서, F 단계에서 게스트를 맵핑할 때 이미 깨진 이미지를 보게 된다.
2. `config_adjust_vm_image_addr`가 필요한 이유는? → config의 주소는 링크타임 VA인데 실제 로드 위치는 부트로더가 정하므로, `img_addr` 기준으로 재계산해야 실물을 가리킨다.
3. 컬러링 구간에서 `cpu_glb_sync`를 재초기화하는 이유는? → 이미지 통째 복사에 토큰 메모리 자체가 포함돼, 새 공간의 토큰이 불일치 상태가 되기 때문.
4. `mem_check_reserved`가 잡아내는 오류의 예는? → config의 `place_phys` 주소/이미지 위치가 어떤 페이지 풀에도 속하지 않는 설정 오류.

---

← [2. cpu_init](02-cpu-sync-ipi.md) | [목차](README.md) | 다음 → [4. platform_init + console_init](04-platform-console-uart.md)
