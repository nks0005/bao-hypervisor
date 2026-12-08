# 부록. hyp master (CPU_MASTER) 전체 작업 상세

[목차](README.md)

- **주체**: hyp BSP (`cpu_is_master()` — `cpu()->id == CPU_MASTER` 한 줄, `src/core/inc/cpu.h` L104–107)
- **요약**: 리셋부터 `vmm_assign_vcpu` 직전까지, '보드 전체에 딱 한 번만' 필요한 초기화를 전부 혼자 수행
- **왜 필요한가**: 페이지 풀·GICD·콘솔·config 같은 전역 공유 자원은 하나뿐이라, 여러 코어가 동시에 초기화하면 깨짐. 1명이 만들고 → fence/배리어로 publish → 나머지가 쓰는 구조.
- **읽는 법**: 절 번호 = `init()`의 실제 호출 순서. 각 절은 [코드 원문] → [해석] → [왜 master만인가].

**공통 패턴 (이걸로 전부 설명됨)**

```
master:  전역 자원 초기화 → fence(쓰기 순서 보장) → 배리어 도착
others:  배리어 대기 → 통과 후 그 자원을 사용
```

배리어는 전부 `cpu_glb_sync` 하나(보드 전체 코어 수 인원). VM 단계의 `vm->sync`와 인원만 다르고 구조는 동일.

---

## 0. 지도 — `init()` 안에서 master 분기가 어디 있는지

`src/core/init.c` (L16–41)

```c
 16 │ void init(cpuid_t cpu_id)
 17 │ {
 18 │     /**
 19 │      * These initializations must be executed first and in fixed order.
 20 │      */
 21 │
 22*│     cpu_init(cpu_id);        // → 절 2 (master: 배리어 토큰 + IPI 테이블)
 23*│     mem_init();              // → 절 3 (master: 페이지 풀 + config + 예약)
 24 │
 25 │     /* -------------------------------------------------------------- */
 26 │
 27*│     platform_init();         // → 절 4 (master: 보드 HW — s32z270 예)
 28 │
 29*│     console_init();          // → 절 5 (master: UART)
 30 │
 31*│     if (cpu_is_master()) {   // → 절 5 (배너)
 32 │         console_printk("Bao Hypervisor %s (%s - %s)\n\r", BAO_VERSION, __DATE__, __TIME__);
 33 │     }
 34 │
 35*│     interrupts_init();       // → 절 6 (master: GICD + IPI)
 36 │
 37*│     vmm_init();              // → 절 7 (master: SMMU/shmem/remio/vm_assign)
 38 │
 39 │     /* Should never reach here */
 40 │     while (1) { }
 41 │ }
```

그 전에 어셈블리 단계(절 1)가 있고, `vmm_init` 이후 hyp master는 평범한 VM 소속 코어로 전환됨(절 8).

---

## 1. boot.S — BSS 클리어 + `_boot_barrier` (C 진입 전)

> CPU_MASTER 확정 자체(L91–119)는 [1. boot.S → CPU_MASTER 확정](01-boot-cpu-master.md) 참고. 여기서는 확정 **이후** master가 추가로 하는 일.

### 1-1. 캐시 무효화 한 번 더 (L136–140)

`src/arch/armv8/aarch64/boot.S`

```asm
136 │	mov x0, #0
137 │	bl	boot_cache_invalidate
138*│	cbnz x9, 1f
139 │	mov x0, #2
140 │	bl	boot_cache_invalidate
141 │1:
```

**해석**

- **L137** — 전원 공통: 레벨 0 캐시 무효화.
- **L138–140** — x9 = '!is_master' 플래그(L95–117에서 설정된 값이 여기까지 살아있음). master만 레벨 2까지 한 번 더 무효화.

### 1-2. BSS 클리어 + 부트 배리어 (L160–180)

```asm
160 │
161 │	/* If this is bsp (cpu 0) boot_clear bss */
162*│	cbnz x9, 1f
163 │	ldr	x16, =_bss_start
164 │	ldr	x17, =_bss_end
165 │	bl	boot_clear
166 │
167 │	adr x5, _boot_barrier
168 │	mov x4, #2
169*│	stlr x4, [x5]
170 │1:
171 │	/* wait for bsp to finish boot_clearing bss */
172 │	ldr x4, =_boot_barrier
173 │2:
174*│	ldar x5, [x4]
175 │	cmp x5, #2
176 │	b.lt 2b
177 │
178 │	isb
179 │
180 │	b init
```

**해석**

- **L162–165** — master만(`x9 == 0`) `_bss_start ~ _bss_end`를 0으로. 아래 `boot_clear` 루프가 8바이트씩 씀.
- **L167–169** — `_boot_barrier = 2`를 `stlr`(store-release)로 기록. BSS 클리어가 관측되기 전에 배리어 값이 먼저 보이는 일을 막는 순서 보장.
- **L172–176** — secondary(master도 클리어 후 재합류)는 `ldar`(load-acquire)로 값이 2가 될 때까지 스핀. acquire라 통과 뒤의 읽기가 클리어보다 앞서지 않음.
- **L180** — 전원 `init(cpu_id)`로 진입. 여기서부터 C.

`boot_clear` 헬퍼 (L188–196)

```asm
188 │.global boot_clear
189 │boot_clear:
190 │2:
191 │	cmp	x16, x17
192 │	b.ge	1f
193*│	str	xzr, [x16], #8
194 │	b	2b
195 │1:
196 │	ret
```

**왜 master만인가**: `.bss`의 전역 변수들(`cpu_glb_sync`, `page_pool_list`, 각종 spinlock…)은 '0으로 초기화돼 있다'는 전제로 동작. 여러 코어가 동시에 지우면 의미가 없고, **지우는 도중에 다른 코어가 읽거나 쓰면** 그 값이 뒤에서 0으로 덮여 버림. 그래서 1명이 지우고 → release store → 나머지는 acquire 폴링으로 기다림.

---

## 2. `cpu_init` — 전역 배리어 토큰 + IPI 핸들러 테이블

`src/core/cpu.c` (L23–44)

```c
 23 │ void cpu_init(cpuid_t cpu_id)
 24 │ {
 25 │     cpu()->id = cpu_id;
 26 │     cpu()->handling_msgs = false;
 27 │     cpu()->interface = cpu_if(cpu()->id);
 28 │
 29 │     cpu_arch_init(cpu_id, img_addr);
 30 │
 31 │     CQ_INIT(cpu()->interface, msgs);
 32 │
 33*│     if (cpu_is_master()) {
 34*│         cpu_sync_init(&cpu_glb_sync, platform.cpu_num);
 35 │
 36 │         ipi_cpumsg_handler_num =
 37 │             (size_t)(_ipi_cpumsg_handlers_id_start - _ipi_cpumsg_handlers_id_start);
 38 │         for (size_t i = 0; i < ipi_cpumsg_handler_num; i++) {
 39 │             ((size_t*)_ipi_cpumsg_handlers_id_start)[i] = i;
 40 │         }
 41 │     }
 42 │
 43*│     cpu_sync_barrier(&cpu_glb_sync);
 44 │ }
```

**해석**

- **L25–31** — 전원 공통: per-cpu `struct cpu`에 id·메시지 큐(`msgs`) 준비. PSCI wake·VGIC IPI의 '받는 편지함'.
- **L34** — `cpu_glb_sync` 토큰을 인원 = `platform.cpu_num`(보드 전체 코어 수)으로 초기화. **이후 절 3~7의 모든 전역 배리어가 이 토큰 하나를 씀.**
- **L36–40** — IPI로 받은 cpu 메시지의 핸들러 ID 테이블 초기화. `_ipi_cpumsg_handlers_id_start/end`는 링커 스크립트가 만들어주는 섹션 경계 심볼 — 그 안의 각 핸들러 슬롯에 인덱스를 기록.
- **L43** — init 단계 첫 전역 배리어. 전원의 `struct cpu` 준비 + master의 토큰 준비가 끝나야 다음으로.

**왜 master만인가**

- 토큰은 전역 1개(`struct cpu_synctoken cpu_glb_sync`, cpu.c L12). 초기값이 `.ready = false`라서, secondary가 L43 배리어에 먼저 도착해도 `cpu_sync_barrier` 안의 `while (!token->ready)`에서 멈춤 → master가 `cpu_sync_init`으로 `ready = true`를 쓸 때까지 안전하게 대기(05 문서의 cpu.h L123 참고).
- 핸들러 테이블도 전역 1벌이라 1명이 채움.

---

## 3. `mem_init` — 페이지 풀 · config · 예약 (master 작업의 본체)

`src/core/mem.c` (L564–606)

```c
564 │ void mem_init(void)
565 │ {
566 │     mem_prot_init();
567 │
568 │     static struct mem_region* root_mem_region = NULL;
569 │
570*│     if (cpu_is_master()) {
571*│         cache_enumerate();
572 │
573*│         if (!mem_setup_root_pool(&root_mem_region)) {
574 │             ERROR("couldn't not initialize root pool\n");
575 │         }
576 │
577 │         /* Insert root pool in pool list */
578*│         list_init(&page_pool_list);
579*│         list_push(&page_pool_list, &(root_mem_region->page_pool.node));
580 │
581*│         config_init();
582 │
583*│         mem_init_reserved();
584 │
585*│         mem_reserve_physical_memory(&root_mem_region->page_pool);
586 │     }
587 │
588*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
589 │
590 │     if (!all_clrs(config.hyp.colors)) {
591*│         mem_color_hypervisor(img_addr, root_mem_region);
592 │     }
593 │
594*│     if (cpu_is_master()) {
595*│         if (!mem_create_ppools(root_mem_region)) {
596 │             ERROR("couldn't create additional page pools\n");
597 │         }
598 │
599*│         if (!mem_check_reserved()) {
600 │             ERROR("Failed to reserved static allocated memory\n");
601 │         }
602 │     }
603 │
604 │     /* Wait for master core to initialize memory management */
605*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
606 │ }
```

**해석 (골격)**

- **L566** — `mem_prot_init`은 if **밖**: 코어별 hyp 주소공간(AS_HYP) 생성이라 전원 실행. 이게 있어야 각 코어가 VA로 메모리를 씀.
- **L570–586** — master 블록 ①: 캐시 탐색 → 루트 풀 → config → 예약.
- **L588** — 배리어 ①. 이 아래부터 secondary도 페이지 풀을 쓰므로 완성 전 진행 금지.
- **L590–592** — 캐시 컬러링이 설정된 경우만 hyp 이미지를 컬러 페이지로 재배치(3-8).
- **L594–602** — master 블록 ②: 추가 풀 + 예약 최종 검증.
- **L605** — 배리어 ②(주석 그대로 'master의 메모리 관리 초기화 대기'). 여기까지 오면 어디서든 `mem_alloc_page` 사용 가능.

### 3-1. `cache_enumerate` — 캐시 기하 파악

`src/core/cache.c` (L45–49)

```c
 45 │ void cache_enumerate(void)
 46 │ {
 47 │     cache_arch_enumerate(&cache_dscr);
 48 │     cache_calc_colors(&cache_dscr, PAGE_SIZE);
 49 │ }
```

**해석**

- **L47** — 아키 레지스터(Arm이면 `CLIDR`, `CCSIDR` 계열)를 읽어 캐시 레벨·라인 크기·셋/웨이를 `cache_dscr`에 기록.
- **L48** — 캐시 크기와 페이지 크기로 **컬러 수** 계산. `config.hyp.colors`가 설정됐을 때 3-8의 컬러링 재배치가 이 값을 사용.

### 3-2. `mem_setup_root_pool` — 루트 페이지 풀 (모든 할당의 공급원)

`src/core/mem.c` (L490–498)

```c
490 │ static bool mem_setup_root_pool(struct mem_region** root_mem_region)
491 │ {
492*│     *root_mem_region = mem_find_root_region();
493 │     if (*root_mem_region == NULL) {
494 │         return false;
495 │     }
496 │
497*│     return pp_root_init(*root_mem_region);
498 │ }
```

`mem_find_root_region` (L464–488) — `platform.regions[]` 중 **hyp 이미지를 통째로 포함하는** region을 찾음(L478: `range_in_range(root_base_addr, root_mem_size, region->base, region->size)`). `calc_root_mem_size`(L50–57)는 `_image_start ~ _image_end` 크기.

`pp_root_init` (L257–274)

```c
257 │ static bool pp_root_init(struct mem_region* root_region)
258 │ {
259 │     struct page_pool* root_pool = &root_region->page_pool;
260*│     root_pool->base = ALIGN(root_region->base, PAGE_SIZE);
261*│     root_pool->num_pages = root_region->size / PAGE_SIZE; /* TODO: what if not
262 │                                                            aligned? */
263*│     root_pool->free = root_pool->num_pages;
264 │
265*│     if (!root_pool_set_up_bitmap(root_pool)) {
266 │         return false;
267 │     }
268*│     if (!pp_root_reserve_hyp_mem(root_pool)) {
269 │         return false;
270 │     }
271 │
272 │     root_pool->last = 0;
273 │     return true;
274 │ }
```

**해석**

- **L260–263** — region 전체를 페이지 단위 풀로: 시작 주소·총 페이지·free 카운터.
- **L265** — 페이지별 할당 여부를 추적하는 **비트맵** 설치. 비트맵 자체도 풀 안에 들어감.
- **L268** — hyp 이미지·cpu private 영역처럼 이미 사용 중인 구간을 풀에서 **선점 제외** — 할당자가 hyp 코드 위를 덮어쓰지 않게.

### 3-3. 풀 리스트 등록 (mem.c L578–579)

`page_pool_list`라는 전역 리스트를 만들고 루트 풀을 첫 노드로 push. 이후 `mem_alloc_ppages`(L549–562)는 이 리스트를 순회하며 여유 있는 풀에서 할당 → 3-9의 추가 풀들이 같은 리스트에 붙음.

### 3-4. `config_init` — VM config 주소 보정

`src/core/config.c` (L7–24)

```c
  7 │ static void config_adjust_vm_image_addr(void)
  8 │ {
  9 │     for (size_t i = 0; i < config.vmlist_size; i++) {
 10 │         struct vm_config* vm_config = &config.vmlist[i];
 11 │         if (!vm_config->image.separately_loaded) {
 12*│             vm_config->image.load_addr = (vm_config->image.load_addr - BAO_VAS_BASE) + img_addr;
 13 │         }
 14 │     }
 15 │ }
 16 │
 17 │ __attribute__((weak)) void config_mem_prot_init(void) { }
 18 │
 19 │ void config_init(void)
 20 │ {
 21*│     config_adjust_vm_image_addr();
 22*│     config_mem_prot_init();
 23 │ }
```

**해석**

- config blob은 hyp 이미지에 링크돼 있고, 안의 VM 이미지 `load_addr`은 **링크타임 가상주소**(BAO_VAS_BASE 기준).
- **L12** — `BAO_VAS_BASE`를 빼고 실제 로드 위치 `img_addr`을 더해 **물리주소**로 변환. 부트로더가 이미지를 어디에 올렸든 상관없게 만드는 재배치.
- **L17/22** — 아키별 hook(기본 no-op).

**왜 master만인가**: `config` 전역 구조체를 **제자리에서 수정**(in-place). 이후 모든 VM master가 이 값을 읽어 stage-2 매핑·예약에 쓰므로, 읽기 전에 단 한 번 변환이 끝나 있어야 함 → 직후 배리어 ①이 그 순서를 보장.

### 3-5. `mem_init_reserved` — 예약 플래그 리셋

`src/core/mem.c` (L319–357)

```c
319 │ static void mem_init_reserved(void)
320 │ {
...
325 │     for (size_t i = 0; i < config.vmlist_size; i++) {
326 │         struct vm_config* vm_cfg = &config.vmlist[i];
...
334*│         if (mem_vm_img_in_phys_rgn(vm_cfg)) {
335*│             vm_cfg->image.reserved = true;
336 │         } else {
337*│             vm_cfg->image.reserved = false;
338 │         }
339 │     }
340 │
341 │     for (size_t i = 0; i < config.vmlist_size; i++) {
...
345*│             if (reg->place_phys) {
346*│                 reg->reserved = false;
347 │             }
...
351 │     for (size_t i = 0; i < config.shmemlist_size; i++) {
...
353*│         if (shmem->place_phys) {
354*│             shmem->reserved = false;
355 │         }
356 │     }
357 │ }
```

**해석**

- **L334–338** — VM 이미지가 같은 VM의 `place_phys` region 안에 완전히 포함되면 `reserved = true`로 **미리 표시** → 3-6에서 이미지를 따로 예약하지 않고 region 예약에 위임(이중 예약 방지). 주석(L328–333)이 말하는 '부분 겹침은 허용 안 함'이 이 규칙의 이유.
- **L345–346 / L353–354** — `place_phys` region과 shmem은 `false`로 리셋 → 3-6이 실제로 예약하고 true로 마킹. 3-10의 검증은 이 플래그를 확인.

### 3-6. `mem_reserve_physical_memory` — VM 이미지·고정 영역을 풀에서 제외

`src/core/mem.c` (L399–443)

```c
399 │ static void mem_reserve_physical_memory(struct page_pool* pool)
400 │ {
...
406 │     for (size_t i = 0; i < config.vmlist_size; i++) {
407 │         struct vm_config* vm_cfg = &config.vmlist[i];
408 │         size_t n_pg = NUM_PAGES(vm_cfg->image.size);
409*│         struct ppages ppages = mem_ppages_get(vm_cfg->image.load_addr, n_pg);
410 │
411*│         if (!vm_cfg->image.reserved && mem_reserve_ppool_ppages(pool, &ppages)) {
412*│             vm_cfg->image.reserved = true;
413 │         }
414 │     }
415 │
416 │     /* for every vm config */
417 │     for (size_t i = 0; i < config.vmlist_size; i++) {
...
422*│             if (reg->place_phys && !reg->reserved) {
...
425*│                 if (mem_reserve_ppool_ppages(pool, &ppages)) {
426*│                     reg->reserved = true;
427 │                 }
...
432 │     for (size_t i = 0; i < config.shmemlist_size; i++) {
433 │         struct shmem* shmem = &config.shmemlist[i];
434*│         if (shmem->place_phys && !shmem->reserved) {
...
436*│             if (mem_reserve_ppool_ppages(pool, &ppages)) {
437*│                 shmem->reserved = true;
438*│                 shmem->phys = ppages.base;
439 │             }
...
443 │ }
```

**해석**

- **L409–413** — 각 VM 이미지의 물리 구간을 풀 비트맵에서 '사용 중'으로 예약. 안 하면 이후 `mem_alloc_page`가 VM 이미지를 통째로 뜯어다 stage-2 테이블 따위로 써버림.
- **L422–427** — `place_phys` region(config가 물리주소를 지정한 영역, pass-through RAM 등)도 같은 방식으로 예약.
- **L434–438** — shmem도 예약 + 실제 base 확정.
- 3-5에서 true로 미리 찍힌 이미지는 L411 조건에서 건너뜀(region 예약이 커버).

### 3-7. 배리어 ① (mem.c L588)

`cpu_sync_and_clear_msgs(&cpu_glb_sync)` — 풀·config·예약 완료를 전원에게 전파. `and_clear_msgs`는 대기하는 동안 자기 메시지 큐의 cpu 메시지를 처리하는 변형(cpu.h L133–147).

### 3-8. `mem_color_hypervisor` — 컬러 파티션 재배치 (조건부, MMU 아키)

`config.hyp.colors`가 비어 있지 않을 때만(mem.c L590). `src/core/mmu/mem.c`의 master 전용 구간:

```c
838*│     if (cpu_is_master()) {
839*│         image_cpy = alloc_space(image_size, &p_image);      // 컬러 페이지 확보
...
850*│         mem_map(&cpu_new->as, va, &p_image, NUM_PAGES(image_size), PTE_HYP_FLAGS);
851*│         shared_pte = pte_addr(pt_get_pte(&cpu_new->as.pt, 0, (vaddr_t)&_image_start));
852 │     } else {
...
856*│         while (shared_pte == 0) { }                          // others: PTE 주소 publish 대기
857 │         pte_set(image_pte, (paddr_t)shared_pte, PTE_TABLE, PTE_HYP_FLAGS);
...
868*│     if (cpu_is_master()) {
...
879*│         memcpy(image_cpy, &_image_start, image_size);        // 이미지 통째 복사(풀 비트맵 포함)
...
888*│         cache_flush_range((vaddr_t)image_cpy, image_size);   // PoC까지 clean → 새 페이지에서 fetch 보장
889 │     }
...
909*│     if (cpu_is_master()) {
910*│         cpu_sync_init(&cpu_glb_sync, platform.cpu_num);      // 복사로 토큰 자체가 이전 → 재초기화
911*│         shared_pte = 0;
912 │     } else {
913*│         while (shared_pte != 0) { }
914 │     }
...
923*│     if (cpu_is_master()) {
...
928*│         memset((void*)va, 0, p_image.num_pages * PAGE_SIZE); // 원본(무컬러) 페이지 0 클리어 후 반환
```

**해석**

- hyp 이미지를 **지정 컬러의 물리 페이지**로 옮겨 캐시 웨이 점유를 파티셔닝. master가 페이지 확보·매핑·복사·캐시 flush, others는 `shared_pte` 스핀으로 PTE만 자기 테이블에 설치.
- **L909–911** — 이미지 통째 복사에 `cpu_glb_sync` 토큰 자체도 포함되므로, 전환 직후 토큰을 **재초기화**하는 특수 구간. 배리어를 쓸 수 없으니 `shared_pte` 정적 변수로 신호를 대신함(코드 주석 L900–908이 그 사정을 설명).
- 컬러링 미설정 시(이 레포의 s32z270 같은 MPU 아키 포함) 이 절 전체가 스킵됨 — 기본 weak 구현은 WARNING만 남김(mem.c L500–508).

### 3-9. `mem_create_ppools` — 나머지 region을 추가 풀로

`src/core/mem.c` (L445–462)

```c
445 │ static bool mem_create_ppools(struct mem_region* root_mem_region)
446 │ {
447 │     for (size_t i = 0; i < platform.region_num; i++) {
448*│         if (&platform.regions[i] != root_mem_region) {
449 │             struct mem_region* reg = &platform.regions[i];
450 │             struct page_pool* pool = &reg->page_pool;
451 │             if (pool != NULL) {
452*│                 if (!pp_init(pool, reg->base, reg->size)) {
453 │                     return false;
454 │                 }
455*│                 mem_reserve_physical_memory(pool);
456*│                 list_push(&page_pool_list, &pool->node);
457 │             }
458 │         }
459 │     }
460 │
461 │     return true;
462 │ }
```

**해석**

- **L448** — 루트가 아닌 platform region마다: 일반 풀(`pp_init`) 생성 →
- **L455** — 그 풀에 대해서도 3-6과 같은 예약(VM 이미지·place_phys·shmem이 이 region에 있을 수 있으므로) →
- **L456** — `page_pool_list`에 추가. 이제 `mem_alloc_ppages`가 여러 풀을 순회.

### 3-10. `mem_check_reserved` — 최종 검증

`src/core/mem.c` (L359–397): 3-5/3-6에서 true가 됐어야 할 것들(모든 VM 이미지, 모든 `place_phys` region, 모든 `place_phys` shmem)을 다시 순회하며 하나라도 `reserved == false`면 실패 → `ERROR`. config 실수(이미지가 어느 풀에도 안 걸리는 주소 등)를 부팅에서 조기에 잡는 장치.

### 3-11. 배리어 ② (mem.c L605)

여기까지가 '메모리 관리 초기화' 전부. 이 시점 이후 전원이 페이지 할당 가능.

**왜 master만인가 (절 3 전체)**: 페이지 풀 비트맵·`page_pool_list`·`config` 구조체는 전부 전역 1벌이고, 초기화 과정이 여러 단계(탐색→풀→예약→검증)라 중간 상태를 others가 보면 안 됨. 1명이 전 과정을 끝내고 두 개의 배리어로 끊어 publish.

---

## 4. `platform_init` — 보드 하드웨어 (master만, 플랫폼별)

`src/core/platform.c` (L19–23)

```c
 19 │ void platform_init(void)
 20 │ {
 21*│     platform_default_init();
 22 │     platform_config_init();
 23 │ }
```

- `platform_default_init`은 플랫폼이 구현. 이 레포의 ARM 플랫폼 `src/platform/s32z270/platform.c` (L91–98):

```c
 91 │ void platform_default_init(void)
 92 │ {
 93*│     if (cpu_is_master()) {
 94*│         plat_iomux();
 95 │
 96*│         plat_clock();
 97 │     }
 98 │ }
```

- **`plat_iomux`** (L55–69) — SIUL2 레지스터를 잠시 맵핑해 UART TX/RX 핀 mux 설정 후 언맵.
- **`plat_clock`** (L71–89) — MC_CGM 레지스터로 콘솔용 클럭 소스(FIRC) 선택 + 분배기 enable 후 언맵.
- `platform_config_init`은 weak 기본 no-op(platform.c L10).

**왜 master만인가 + 왜 이 위치인가**: 핀 mux·클럭은 보드 전역 하드웨어 상태라 1명이 설정. 그리고 바로 다음이 `console_init`(절 5) — **UART가 동작하려면 핀과 클럭이 먼저**라서 호출 순서가 `platform_init → console_init`으로 고정돼 있음(init.c L27–29).

---

## 5. `console_init` + 배너 — 로그 출력 경로 개설

`src/core/console.c` (L21–40)

```c
 21 │ void console_init(void)
 22 │ {
 23*│     if (cpu_is_master()) {
 24 │         if ((platform.console.base & PAGE_OFFSET_MASK) != 0) {
 25 │             WARNING("console base must be page aligned\n");
 26 │         }
 27 │
 28*│         uart = (void*)mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA,
 29 │             platform.console.base, NUM_PAGES(sizeof(*uart)));
 30 │
 31*│         fence_sync_write();
 32 │
 33*│         uart_init(uart);
 34*│         uart_enable(uart);
 35 │
 36*│         console_ready = true;
 37 │     }
 38 │
 39*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
 40 │ }
```

**해석**

- **L28–29** — UART MMIO를 hyp 주소공간에 매핑. 절 3의 페이지 풀이 살아 있어야 가능 → 순서 고정 이유.
- **L31–34** — fence 후 UART 컨트롤러 초기화·enable.
- **L36** — `console_ready = true`. `console_write`(L43–52)는 `while (!console_ready);`로 스핀하므로, 이 플래그 전에 secondary가 출력을 시도하면 멈춤 — master가 열어줘야 해제.
- **L39** — 배리어로 '콘솔 준비 완료'를 전원에게 확정.

배너 (init.c L31–33): master만 `Bao Hypervisor %s ...` 출력. secondary는 부팅 내내 자기 로그를 찍을 수 있지만 배너는 1회.

**왜 master만인가**: UART는 보드에 하나. MMIO 맵 + 초기화를 여럿이 하면 맵·설정이 충돌. 이후 `console_printk`는 `console_lock` 스핀락(console.c L19, 64)으로 다중 코어 출력을 직렬화 — '초기화는 1명, 사용은 전원, 동시 사용은 락'의 전형.

---

## 6. `interrupts_init` — GICD + maintenance IRQ + IPI

`src/core/interrupts.c` (L67–74)

```c
 67 │ void interrupts_init(void)
 68 │ {
 69*│     interrupts_arch_init();       // → gic_init (아래)
 70 │
 71*│     interrupts_arch_ipi_init();   // → IPI 예약 (아래)
 72 │
 73*│     cpu_sync_barrier(&cpu_glb_sync);
 74*│     interrupts_cpu_enable(interrupts_ipi_id, true);
 75 │ }
```

### 6-1. `gic_init` — master 블록

`src/arch/armv8/gic.c` (L79–98)

```c
 79 │ void gic_init(void)
 80 │ {
 81 │     if (GIC_VERSION == GICV3) {
 82 │         /* GICv3 CPU interface를 시스템 레지스터(ICC_*)로 사용 */
 83 │         sysreg_icc_sre_el2_write(ICC_SRE_SRE_BIT | ICC_SRE_ENB_BIT);
 84 │         ISB();
 85 │     }
 86 │
 87*│     if (cpu_is_master()) {
 88*│         gic_map_mmio();
 89*│         gicd_init();
 90*│         NUM_LRS = gich_num_lrs();
 91 │     }
 92 │
 93*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
 94 │
 95*│     gic_cpu_init();
 96 │
 97*│     interrupts_cpu_enable(gic_maintenance_id, true);
 98 │ }
```

- **L83** — 전원: GICv3 시스템 레지스터 인터페이스 활성화(코어별 레지스터라 if 밖).
- **L88** — `gic_map_mmio`(gicv3.c L97–103): GICD·GICR MMIO를 hyp AS에 맵하고 **전역 포인터** `gicd`/`gicr`에 저장. 이 포인터를 전원이 공유하므로 master가 쓰고 배리어로 publish.
- **L89** — `gicd_init`(아래 6-2) — distributor는 보드에 하나.
- **L90** — `NUM_LRS = gich_num_lrs()`(gicv3.c L23–26): `ICH_VTR_EL2`에서 List Register 개수 읽어 전역에 저장. VGIC가 vIRQ 주입 시 LR을 관리하는 상한 — VM의 VGIC는 전원이 이 값을 읽음.
- **L93** — 배리어: GICD 준비 + `gicd` 포인터 + `NUM_LRS` publish.
- **L95** — 그 후 전원이 `gic_cpu_init`(코어별 GICR redistributor·CPU 인터페이스).

### 6-2. `gicd_init` — distributor를 'known state'로

`src/arch/armv8/gic.c` (L28–75)

```c
 28 │ static void gicd_init(void)
 29 │ {
 30 │     size_t int_num = gic_num_irqs();
 31 │
 32 │     /* Bring distributor to known state */
 33 │     for (size_t i = GIC_NUM_PRIVINT_REGS; i < GIC_NUM_INT_REGS(int_num); i++) {
 34 │         /**
 35 │          * Make sure all interrupts are not enabled, non pending, non active.
 36 │          */
 37*│         gicd->IGROUPR[i] = ~0U;
 38*│         gicd->ICENABLER[i] = ~0U;
 39*│         gicd->ICPENDR[i] = ~0U;
 40*│         gicd->ICACTIVER[i] = ~0U;
 41 │     }
 42 │
 43 │     /* All interrupts have lowest priority possible by default */
 44 │     for (size_t i = GIC_NUM_PRIO_REGS(GIC_CPU_PRIV); i < GIC_NUM_PRIO_REGS(int_num); i++) {
 45*│         gicd->IPRIORITYR[i] = ~0U;
 46 │     }
 47 │
 48 │     if (GIC_VERSION == GICV2) {
...
 56 │     } else {
 57 │         for (size_t i = GIC_CPU_PRIV; i < GIC_MAX_INTERUPTS; i++) {
 58*│             gicd->IROUTER[i] = GICD_IROUTER_INV;
 59 │         }
 60 │
 61 │         /* Enable distributor and affinity routing */
 62*│         gicd->CTLR |= GICD_CTLR_ARE_NS_BIT | GICD_CTLR_ENA_BIT;
 63 │     }
...
 69 │     /* LR spill/EOI 등 → maintenance IRQ. 핸들러: gic_maintenance_handler (vgic.c) */
 70*│     gic_maintenance_id =
 71 │         interrupts_reserve(platform.arch.gic.maintenance_id, gic_maintenance_handler);
 72 │     if (gic_maintenance_id == INVALID_IRQID) {
 73 │         ERROR("Failed to reserve GIC maintenance interrupt\n");
 74 │     }
 75 │ }
```

**해석**

- **L37–40** — 모든 SPI를 group 1·disable·non-pending·non-active로 리셋.
- **L44–46** — 우선순위는 전부 최저로.
- **L57–62** — GICv3: 라우팅 전부 invalid로 둔 뒤 affinity routing(ARE_NS) + enable. 이후 IRQ를 VM에 줄 때 IROUTER가 실제 코어로 채워짐.
- **L70–71** — **maintenance IRQ 예약**: VGIC의 LR 부족(spill)·EOI 통지를 hyp가 받는 통로. `interrupts_reserve`로 핸들러 등록 + 전역 비트맵에 소유 표시 → 나중에 `interrupts_handle`이 이 IRQ를 `HANDLED_BY_HYP`로 분기(interrupts.c L99–116).

### 6-3. IPI 예약

`src/core/interrupts.c` (L54–63)

```c
 54 │ __attribute__((weak)) void interrupts_arch_ipi_init(void)
 55 │ {
 56*│     if (cpu_is_master()) {
 57*│         interrupts_ipi_id = interrupts_reserve(IPI_CPU_MSG, (irq_handler_t)cpu_msg_handler);
 58 │         if (interrupts_ipi_id == INVALID_IRQID) {
 59 │             ERROR("Failed to reserve IPI_CPU_MSG interrupt\n");
 60 │         }
 61 │     }
 62 │ }
```

**해석**

- **L57** — `IPI_CPU_MSG` SGI를 예약하고 핸들러 = `cpu_msg_handler`(절 2의 코어별 메시지 큐를 비우는 함수). 코어 간 '메시지 왔다' 신호의 통로.
- 예약 = 전역 `interrupt_handlers[]`·`global_interrupt_bitmap` 수정이라 1명이 하고, L73 배리어 후 **L74에서 전원이 각자 enable**.

**왜 master만인가 (절 6 전체)**: GICD·핸들러 테이블·IRQ 비트맵은 전부 보드 전역 1벌. 반대로 GICR/CPU 인터페이스·SRE·enable은 코어별이라 전원 분담 — '전역 1개는 master, 코어별은 전원'이라는 Bao 분업의 대표 예.

---

## 7. `vmm_init` 진입부 — 아키 전역 · shmem · remio · `vm_assign`

`src/core/vmm.c` (L128–141)

```c
128 │ void vmm_init()
129 │ {
130*│     vmm_arch_init();        // → 7-1 (aarch64: parange / armv8-r: CNTFRQ)
131*│     vmm_io_init();          // → 7-2 (SMMU)
132*│     shmem_init();           // → 7-3
133*│     remio_init();           // → 7-4
134 │
135*│     if (cpu_is_master()) {
136 │         for (size_t i = 0; i < CONFIG_VM_NUM; i++) {
137*│             vm_assign[i].lock = SPINLOCK_INITVAL;
138*│             cpu_sync_init(&vm_assign[i].root_sync, config.vmlist[i].platform.cpu_num);
139 │         }
140 │     }
141 │
142*│     cpu_sync_barrier(&cpu_glb_sync);
```

### 7-1. `vmm_arch_init` — HCR은 전원, 규격 확정은 master

`src/arch/armv8/vmm.c` (L10–22): `HCR_EL2 = VM|IMO|FMO|TSC (+RW|APK|API)` 설정은 **코어별 레지스터라 전원이 각각** 수행 — master 전용 아님. master 전용은 그 안의 `vmm_arch_profile_init()`에 있음.

**(a) aarch64 — stage-2 규격(parange) 확정** `src/arch/armv8/armv8-a/aarch64/vmm.c` (L10–53)

```c
 10 │ void vmm_arch_init_tcr(void)
 11 │ {
...
 21*│     static size_t min_parange = 0x7;
 22 │     static spinlock_t lock = SPINLOCK_INITVAL;
 23 │
 24*│     size_t temp_parange = sysreg_id_aa64mmfr0_el1_read() & ID_AA64MMFR0_PAR_MSK;
 25 │     spin_lock(&lock);
 26*│     if (temp_parange < min_parange) {
 27*│         min_parange = temp_parange;
 28 │     }
 29 │     spin_unlock(&lock);
 30 │
 31*│     cpu_sync_barrier(&cpu_glb_sync);
 32 │
 33*│     if (cpu_is_master()) {
 34*│         parange = min_parange;
 35*│         if (parange_table[parange] < 44) {
 36 │             for (size_t i = 0; i < vm_pt_dscr->lvls - 1; i++) {
 37*│                 vm_pt_dscr->lvl_wdt[i] = vm_pt_dscr->lvl_wdt[i + 1];
 38*│                 vm_pt_dscr->lvl_off[i] = vm_pt_dscr->lvl_off[i + 1];
 39*│                 vm_pt_dscr->lvl_term[i] = vm_pt_dscr->lvl_term[i + 1];
 40 │             }
 41*│             vm_pt_dscr->lvl_wdt[0] = parange_table[parange];
 42*│             vm_pt_dscr->lvls = vm_pt_dscr->lvls - 1;
 43 │         }
 44 │     }
 45 │
 46*│     cpu_sync_barrier(&cpu_glb_sync);
 47 │
 48 │     uint64_t vtcr = VTCR_RES1 | ((parange << VTCR_PS_OFF) & VTCR_PS_MSK) | VTCR_TG0_4K |
 49 │         VTCR_ORGN0_WB_RA_WA | VTCR_IRGN0_WB_RA_WA | VTCR_T0SZ(64 - parange_table[parange]) |
 50 │         VTCR_SH0_IS | ((parange_table[parange] < 44) ? VTCR_SL0_12 : VTCR_SL0_01);
 51 │
 52*│     sysreg_vtcr_el2_write(vtcr);
 53 │ }
```

**해석**

- **L24–29** — 전원이 자기 `ID_AA64MMFR0_EL1.PARange`(물리주소 크기)를 읽어 **최솟값**을 static 변수에 모음(이기종 클러스터 대비 — 주석 L12–18).
- **L33–43** — master만: 확정된 `parange`를 전역에 쓰고, 44비트 미만이면 stage-2 시작 레벨을 L1로 낮추도록 **페이지테이블 규격 테이블(`vm_pt_dscr`)을 한 칸씩 시프트해 패치**. VM마다 다르면 stage-2 walk가 코어마다 달라지므로 전 VM 공통 규격 1개를 여기서 확정.
- **L46–52** — 배리어 후 전원이 같은 값으로 `VTCR_EL2` 작성.

**(b) armv8-r — 타이머 주파수 확정** `src/arch/armv8/armv8-r/vmm.c` (L15–50)

```c
 15 │ void vmm_arch_profile_init()
 16 │ {
 17*│     if (cpu_is_master()) {
 18*│         unsigned long cur_cntfrq = sysreg_cntfrq_el0_read();
 19*│         if (cur_cntfrq != 0UL) {
 20*│             timer_freq = (uint32_t)cur_cntfrq;
 21*│         } else if (platform.arch.generic_timer.fixed_freq != 0) {
 22*│             timer_freq = (uint32_t)platform.arch.generic_timer.fixed_freq;
 23 │         } else {
...
 33*│             timer_ctl->CNTCR |= GENERIC_TIMER_CNTCTL_CNTCR_EN;   // system counter ON
...
 36*│             timer_freq = (uint32_t)timer_ctl->CNTDIF0;           // 주파수를 하드웨어에서 판독
...
 41 │     }
 42 │
 43*│     cpu_sync_barrier(&cpu_glb_sync);
 44 │
 45 │     /* Program CNTFRQ_EL0 and verify. */
 46*│     sysreg_cntfrq_el0_write(timer_freq);
 47 │     if (sysreg_cntfrq_el0_read() != (unsigned long)timer_freq) {
 48 │         ERROR("failed to program CNTFRQ_EL0 to %lu Hz\n", (unsigned long)timer_freq);
 49 │     }
 50 │ }
```

**해석**

- **L18–22** — 주파수 결정 우선순위: ① `CNTFRQ_EL0`에 이미 값이 있음 → ② config의 `fixed_freq` →
- **L24–36** — ③ 둘 다 없으면 system counter(CNTControl)를 맵핑해 enable 후 `CNTDIF0`에서 읽고 언맵.
- **L43–48** — master가 정한 `timer_freq`를 배리어로 publish → 전원이 각자 `CNTFRQ_EL0`에 쓰고 검증. 게스트의 타이머 에뮬 기준이 되는 값.

### 7-2. `vmm_io_init` → `io_init` → SMMU

`src/core/mmu/io.c` (L14–17) → `src/arch/armv8/armv8-a/iommu.c` (L12–20)

```c
 14 │ void io_init(void)
 15 │ {
 16*│     iommu_arch_init();
 17 │ }
```

```c
 12 │ bool iommu_arch_init(void)
 13 │ {
 14*│     if (cpu_is_master() && platform.arch.smmu.base) {
 15*│         smmu_init();
 16*│         return true;
 17 │     }
 18 │
 19 │     return false;
 20 │ }
```

**해석** — SMMU는 보드 전역 1개: master가 `smmu_init`으로 컨텍스트 뱅크·스트림 테이블 초기화. 이후 VM의 디바이스 DMA 격리(F 단계 `io_vm_add_device`)가 여기서 만든 틀을 사용. `platform.arch.smmu.base == 0`이면(SMMU 없는 보드) 아무것도 안 함.

### 7-3. `shmem_init` — VM 간 공유메모리 재료 준비

`src/core/shmem.c` (L37–49)

```c
 37 │ void shmem_init()
 38 │ {
 39*│     if (cpu_is_master()) {
 40*│         shmem_table_size = config.shmemlist_size;
 41*│         shmem_table = config.shmemlist;
 42 │
 43 │         for (size_t i = 0; i < config.shmemlist_size; i++) {
 44*│             shmem_table[i].lock = SPINLOCK_INITVAL;
 45*│             shmem_table[i].cpu_masters = 0;
 46 │         }
 47 │
 48*│         shmem_alloc();
 49 │     }
 50 │ }
```

**해석**

- **L40–41** — config의 shmem 목록을 전역 테이블로 연결(이후 `shmem_get(id)`으로 조회 — F 단계 `vm_init_ipc`가 사용).
- **L44–45** — 각 shmem의 lock + `cpu_masters` 비트맵 초기화(어느 VM master들이 이 shmem을 맵했는지 추적).
- **L48** — `shmem_alloc`(L13–24): `place_phys`가 **아닌** shmem은 config에 물리주소가 없으므로 여기서 페이지 풀에서 할당해 `shmem->phys` 확정.

### 7-4. `remio_init` — remote I/O 프레임워크

`src/core/remio.c` (L309–325)

```c
309 │ void remio_init(void)
310 │ {
311 │     size_t counter[REMIO_NUM_DEV_TYPES] = { 0 };
312 │
313 │     /** Only execute the Remote I/O initialization routine on the master CPU */
314*│     if (!cpu_is_master()) {
315*│         return;
316 │     }
317 │
318*│     objpool_init(&remio_device_pool);
319*│     objpool_init(&remio_request_pool);
320*│     list_init(&remio_device_list);
321 │
322 │     /** Create the Remote I/O devices based on the VM configuration */
323 │     for (size_t vm_id = 0; vm_id < config.vmlist_size; vm_id++) {
...
```

**해석** — device/request 오브젝트 풀 + 디바이스 리스트 초기화 후, config의 `remio_devs`를 순회하며 backend 디바이스를 생성(한 VM의 디바이스 접근을 다른 VM/backend 코어가 대신 처리하는 프레임워크). 풀·리스트가 전역이라 master만(L313 주석이 명시).

### 7-5. `vm_assign[]` 초기화 (vmm.c L135–140)

- VM별 `lock`(vmm_assign_vcpu의 선점 놀이용) + `root_sync` 배리어 토큰(인원 = 그 VM의 `cpu_num`).
- 이것이 있어야 다음 단계인 `vmm_assign_vcpu`의 spinlock과 `vm_init`의 첫 배리어(`vm_init_sync`, vm.c L317)가 동작.
- **왜 master만인가**: 배열 전체를 초기화한 뒤 L142 배리어로 publish — 안 하면 secondary가 쓰레기 lock을 잡음.

---

## 8. 이후 — hyp master도 평범한 VM 소속 코어로

L142 배리어를 지나면 hyp master의 특별 임무는 **끝**. 이후 `vmm_assign_vcpu`(vmm.c L26–49)에서 자기도 다른 코어들과 동등하게 `cpu_affinity`에 따라 VM에 합류하고, 자기 VM에 첫 번째로 도착하면 **VM master 역할을 겸임**(`vm->master`, [5. A — vm_master_init](05-a-vm-master-init.md)). 즉:

```
리셋 ~ vmm_assign_vcpu 직전 : hyp master  = 보드의 설립자 (전역 1번 작업)
vmm_assign_vcpu 이후        : VM master   = 자기 VM의 조립자 (VM당 1번 작업)
                              ← hyp master가 겸할 수도, 아닐 수도 (affinity에 따라)
```

---

## 전체 요약 표

| 절 | master 작업 | 파일 (핵심 라인) | 한 줄 이유 |
|---|---|---|---|
| 1 | BSS 클리어 + `_boot_barrier` 해제 | `arch/armv8/aarch64/boot.S` L162–169 | 전역 변수의 '0 초기화' 전제를 1명이 만들고 release |
| 2 | `cpu_glb_sync` 토큰 + IPI 핸들러 테이블 | `core/cpu.c` L33–41 | 이후 모든 전역 배리어의 토큰, 전역 1개 |
| 3-1 | 캐시 기하·컬러 수 파악 | `core/cache.c` L45–49 | 컬러링의 기준값 |
| 3-2/3 | 루트 페이지 풀 생성 + 리스트 등록 | `core/mem.c` L573–579 | 모든 `mem_alloc_page`의 공급원 |
| 3-4 | config VM 이미지 주소 VA→PA 보정 | `core/config.c` L12 | 전원이 읽는 전역 config를 in-place 수정 |
| 3-5/6 | 예약 플래그 리셋 + VM 이미지/고정 영역 예약 | `core/mem.c` L319–443 | 할당자가 hyp·VM 이미지를 덮지 않게 |
| 3-8 | (컬러링 시) hyp 이미지 컬러 페이지 복사 | `core/mmu/mem.c` L838–928 | 1벌만 복사 + PTE를 others와 공유 |
| 3-9/10 | 추가 풀 생성 + 예약 최종 검증 | `core/mem.c` L445–462, 359–397 | 멀티 region 지원 + config 오류 조기 검출 |
| 4 | 보드 HW (s32z270: UART 핀 mux·클럭) | `platform/s32z270/platform.c` L93–96 | console 직전에 UART 하드웨어 준비 |
| 5 | UART 맵·초기화·`console_ready` + 배너 | `core/console.c` L23–36 | UART 1개; 이후 사용은 spinlock으로 직렬화 |
| 6 | GICD 맵·known state·ARE/ENA, maintenance·IPI IRQ 예약, `NUM_LRS` | `arch/armv8/gic.c` L87–90 | distributor·핸들러 테이블·비트맵 전역 1벌 |
| 7-1 | parange 확정 + `vm_pt_dscr` 패치 (aarch64) / `timer_freq` 확정 (armv8-r) | `armv8-a/aarch64/vmm.c` L33–43, `armv8-r/vmm.c` L17–41 | 전 VM 공통 stage-2 규격·타이머 기준 1개 |
| 7-2 | SMMU 초기화 | `armv8-a/iommu.c` L14–16 | 보드 전역 IOMMU |
| 7-3 | shmem 테이블 + 물리 할당 | `core/shmem.c` L39–48 | VM 간 IPC 재료 |
| 7-4 | remio 풀·디바이스 생성 | `core/remio.c` L314–320 | 전역 풀·리스트 |
| 7-5 | `vm_assign[]` lock + `root_sync` | `core/vmm.c` L135–139 | VM master 선점·VM 첫 배리어의 운동장 |

**한 문장 요약**: hyp master는 *전역 자원(1벌)을 만들고 배리어로 publish하는 사람* — 이 사람의 작업이 끝나야 다른 코어들이 페이지를 할당하고, 로그를 찍고, IRQ를 받고, VM에 배정될 수 있다.

---

[목차](README.md) | 관련: [1. boot.S → CPU_MASTER 확정](01-boot-cpu-master.md) · [2. init](02-init.md) · [5. A — vm_master_init](05-a-vm-master-init.md)
