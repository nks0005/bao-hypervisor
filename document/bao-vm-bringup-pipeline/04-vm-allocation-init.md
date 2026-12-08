# 4. 0 — vm_allocation_init

← [3. vmm](03-vmm-affinity-alloc.md) | [목차](README.md) | 다음 → [5. A vm_master_init](05-a-vm-master-init.md)

- **주체**: 해당 VM 소속 전원
- **요약**: 할당해 둔 연속 블록 안에서 vm / vcpus 포인터만 연결
- **왜 필요한가**: 이후 모든 단계가 같은 vm·vcpu 배열을 참조하도록 포인터 그래프를 먼저 고정. 여기서 새 메모리 할당은 없음.

**개념 보충**

- `vmm_alloc_vm`이 만든 연속 블록의 레이아웃: `[struct vm][정렬 패딩][struct vcpu × cpu_num]`. `base + vcpus_offset`이 vcpu 배열의 시작.
- 할당은 이미 끝났고, 여기선 `struct vm` 안의 `vcpus` 포인터만 그 오프셋에 연결.

## `src/core/vm.c` (L298–303)

```c
298 │ static struct vm* vm_allocation_init(struct vm_allocation* vm_alloc)
299 │ {
300*│     struct vm* vm = vm_alloc->vm;
301*│     vm->vcpus = vm_alloc->vcpus;
302 │     return vm;
303 │ }
```

**해석**

- **L300–301** — vmm 단계의 `vmm_alloc_vm`이 만든 연속 블록(`[struct vm][struct vcpu × N]`) 안의 오프셋을 구조체에 연결.

---

← [3. vmm](03-vmm-affinity-alloc.md) | [목차](README.md) | 다음 → [5. A vm_master_init](05-a-vm-master-init.md)
