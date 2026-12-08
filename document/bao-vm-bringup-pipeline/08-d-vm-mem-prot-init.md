# 8. D — vm_mem_prot_init

← [7. C vm_vcpu_init](07-c-vm-vcpu-init.md) | [목차](README.md) | 다음 → [9. E vm_arch_init](09-e-vm-arch-init.md)

- **주체**: VM master만
- **요약**: stage-2용 빈 주소공간(AS) 생성 (master만)
- **왜 필요한가**: E가 VTTBR에 루트 PT 물리주소를 올리고, F가 그 PT에 매핑을 채우려면 AS 객체가 먼저 존재해야 함. 아직 매핑은 0개.
- **동기화**: 직후 barrier — secondary도 E에서 같은 `vm->as`를 쓰므로 master의 `as_init` 완료를 기다림.

**개념 보충**

- stage-2 페이지테이블도 hyp 페이지 풀(mem_init이 준비)에서 나오는 평범한 메모리.
- 이 시점 PTE는 전부 0(무효) — 게스트가 무엇을 접근해도 abort이고, F 단계가 유효한 매핑을 채움.

## `src/core/mmu/vm.c` (L11–14)

```c
11 │ void vm_mem_prot_init(struct vm* vm, const struct vm_config* vm_config)
12 │ {
13*│     as_init(&vm->as, AS_VM, NULL, vm_config->colors);
14 │ }
```

**해석**

- **L13** — AS_VM 타입 주소공간 + 빈 루트 페이지테이블 할당. colors는 캐시 컬러링 파티션(플랫폼 지원 시).

## `src/core/mmu/mem.c` — as_init (L962–979)

```c
962 │ void as_init(struct addr_space* as, enum AS_TYPE type, pte_t* root_pt, colormap_t colors)
963 │ {
964 │     as->type = type;
965*│     as->pt.dscr = type == AS_HYP || type == AS_HYP_CPY ? hyp_pt_dscr : vm_pt_dscr;
966 │     as->id = as_id_alloc(as);
967 │     as->colors = colors;
968 │     as->lock = SPINLOCK_INITVAL;
969 │
970*│     if (root_pt == NULL) {
971 │         size_t n = NUM_PAGES(pt_size(&as->pt, 0));
972*│         root_pt = (pte_t*)mem_alloc_page(n,
973 │             type == AS_HYP || type == AS_HYP_CPY ? SEC_HYP_PRIVATE : SEC_HYP_VM, MEM_ALIGN_REQ);
974*│         memset((void*)root_pt, 0, n * PAGE_SIZE);
975 │     }
976*│     as->pt.root = root_pt;
977 │
978 │     as_arch_init(as);
979 │ }
```

**해석**

- **L965** — 페이지테이블 규격(dscr) 선택 — hyp용과 VM(stage-2)용은 레벨 수·주소 크기가 다름.
- **L970–974** — `root_pt == NULL`이면 루트 테이블을 페이지 풀에서 새로 할당 + 전부 0. `vm_mem_prot_init`은 NULL로 호출하므로 항상 이 경로 → '빈' stage-2.
- **L973** — VM용은 `SEC_HYP_VM` 섹션에서 할당 (VM 구조 전용 영역).
- **L976** — `as->pt.root` 확정 — E 단계가 이 포인터의 물리주소를 VTTBR에 씀.

---

← [7. C vm_vcpu_init](07-c-vm-vcpu-init.md) | [목차](README.md) | 다음 → [9. E vm_arch_init](09-e-vm-arch-init.md)
