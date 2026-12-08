# 3. vmm: affinity 배정 + 할당

← [2. init](02-init.md) | [목차](README.md) | 다음 → [4. allocation_init](04-vm-allocation-init.md)

- **주체**: 해당 VM 소속 전원
- **요약**: config의 cpu_affinity로 이 물리 코어의 소속 VM·역할 결정, vm+vcpu[] 블록 할당
- **왜 필요한가**: Bao는 런타임 스케줄러가 없음. 부팅 때 pCPU→VM 소속을 고정해야 vCPU ID·배리어 인원·IRQ 소유가 전부 확정됨.

**개념 보충**

- 각 pCPU는 자기 hyp 주소공간(AS)만 쓴다. master가 할당한 `struct vm` 물리 페이지를 secondary도 접근하려면 자기 AS에 같은 물리 페이지를 매핑해야 함 — 그래서 '할당(alloc)'과 '설치(install)'가 분리돼 있음.

## `src/core/vmm.c` — vmm_assign_vcpu (L26–49)

```c
 26 │ static bool vmm_assign_vcpu(bool* master, vmid_t* vm_id)
 27 │ {
 28 │     bool assigned = false;
 29 │     *master = false;
 30 │     /* Assign cpus according to vm affinity. */
 31 │     for (size_t i = 0; i < config.vmlist_size && !assigned; i++) {
 32*│         if (config.vmlist[i].cpu_affinity & (1UL << cpu()->id)) {
 33 │             spin_lock(&vm_assign[i].lock);
 34*│             if (!vm_assign[i].master) {
 35*│                 vm_assign[i].master = true;
 36 │                 vm_assign[i].ncpus++;
 37 │                 vm_assign[i].cpus |= (1UL << cpu()->id);
 38*│                 *master = true;
 39 │                 assigned = true;
 40 │                 *vm_id = i;
 41*│             } else if (vm_assign[i].ncpus < config.vmlist[i].platform.cpu_num) {
 42 │                 assigned = true;
 43 │                 vm_assign[i].ncpus++;
 44 │                 vm_assign[i].cpus |= (1UL << cpu()->id);
 45 │                 *vm_id = i;
 46 │             }
 47 │             spin_unlock(&vm_assign[i].lock);
 48 │         }
 49 │     }
```

**해석**

- **L32** — `config.vmlist[i].cpu_affinity` 비트에 자기 물리 ID가 있어야 이 VM 후보.
- **L34–40** — 아직 master가 없으면 자기가 첫 합류자 = VM master (`*master=true`).
- **L41–45** — 이미 master가 있으면 `cpu_num` 미만일 때만 일반 vCPU로 합류.
- **L33/47** — lock 안에서 ncpus·cpus 갱신 — 여러 코어가 동시에 부팅해도 중복 배정 없음.

## `src/core/vmm.c` — vmm_init 꼬리 (L141–154)

```c
141 │     cpu_sync_barrier(&cpu_glb_sync);
142 │
143 │     bool master = false;
144 │     vmid_t vm_id = INVALID_VMID;
145*│     if (vmm_assign_vcpu(&master, &vm_id)) {
146*│         struct vm_allocation* vm_alloc = vmm_alloc_install_vm(vm_id, master);
147 │         struct vm_config* vm_config = &config.vmlist[vm_id];
148*│         struct vm* vm = vm_init(vm_alloc, &vm_assign[vm_id].root_sync, vm_config, master, vm_id);
149 │         cpu_sync_barrier(&vm->sync);
150*│         vcpu_run(cpu()->vcpu);
151 │     } else {
152*│         cpu_powerdown();
153 │     }
154 │ }
```

**해석**

- **L146** — master는 여기서 `struct vm` + `vcpu[cpu_num]` 연속 블록을 `mem_alloc_page`로 할당·zero, secondary는 `install_info_ready` 플래그를 기다려 같은 블록을 자기 hyp AS에 설치.
- **L148** — `vm_init` — 다음 섹션들(0~F)의 본체.
- **L149–150** — VM 소속 전원이 barrier로 모인 뒤 각자 `vcpu_run`으로 진입.
- **L151–152** — 어느 VM에도 배정 못 받은 코어는 powerdown.

## `src/core/vmm.c` — vmm_alloc_vm (L79–105)

```c
 79 │ static bool vmm_alloc_vm(struct vm_allocation* vm_alloc, struct vm_config* vm_config)
 80 │ {
 81 │     /**
 82 │      * We know that we will allocate a block aligned to the PAGE_SIZE, which is guaranteed to
 83 │      * fulfill the alignment of all types. However, to guarantee the alignment of all fields, when
 84 │      * we calculate the size of a field in the vm_allocation struct, we must align the previous
 85 │      * total size calculated until that point, to the alignment of the type of the next field.
 86 │      */
 87 │
 88 │     size_t total_size = sizeof(struct vm);
 89*│     size_t vcpus_offset = ALIGN(total_size, _Alignof(struct vcpu));
 90*│     total_size = vcpus_offset + (vm_config->platform.cpu_num * sizeof(struct vcpu));
 91*│     total_size = ALIGN(total_size, PAGE_SIZE);
 92 │
 93*│     void* allocation = mem_alloc_page(NUM_PAGES(total_size), SEC_HYP_VM, MEM_ALIGN_NOT_REQ);
 94 │     if (allocation == NULL) {
 95 │         return false;
 96 │     }
 97*│     memset((void*)allocation, 0, total_size);
 98 │
 99 │     vm_alloc->base = (vaddr_t)allocation;
100 │     vm_alloc->size = total_size;
101*│     vm_alloc->vm = (struct vm*)vm_alloc->base;
102*│     vm_alloc->vcpus = (struct vcpu*)(vm_alloc->base + vcpus_offset);
103 │
104 │     return true;
105 │ }
```

**해석**

- **L89–92** — `[struct vm][정렬 패딩][struct vcpu × cpu_num]` 한 덩어리 크기 계산. 타입 정렬을 맞추는 게 긴 주석의 요지.
- **L94–98** — `SEC_HYP_VM` 섹션(VM 내부 구조 전용)에서 통째로 페이지 할당 + zero.
- **L102–103** — 이 두 포인터가 alloc0(`vm_allocation_init`)에서 `struct vm`에 연결되는 값.

## `src/core/vmm.c` — vmm_alloc_install_vm (L108–126)

```c
108 │ static struct vm_allocation* vmm_alloc_install_vm(vmid_t vm_id, bool master)
109 │ {
110 │     struct vm_allocation* vm_alloc = &vm_assign[vm_id].vm_alloc;
111 │     struct vm_config* vm_config = &config.vmlist[vm_id];
112*│     if (master) {
113 │         if (!vmm_alloc_vm(vm_alloc, vm_config)) {
114 │             ERROR("Failed to allocate vm internal structures\n");
115 │         }
116*│         vm_assign[vm_id].vm_install_info = vmm_get_vm_install_info(vm_alloc);
117*│         fence_ord_write();
118*│         vm_assign[vm_id].install_info_ready = true;
119 │     } else {
120*│         while (!vm_assign[vm_id].install_info_ready) { }
121 │         fence_ord_read();
122*│         vmm_vm_install(&vm_assign[vm_id].vm_install_info);
123 │     }
124 │
125 │     return vm_alloc;
126 │ }
```

**해석**

- **L112–118** — master만 블록 할당 → `install_info`로 publish. fence로 쓰기 순서를 보장한 뒤 ready 플래그.
- **L120** — secondary는 ready가 뜰 때까지 스핀 대기.
- **L122** — `vmm_vm_install`: 같은 물리 페이지들을 자기 hyp AS에 매핑. 이제 이 코어도 같은 `struct vm`을 읽고 씀 — VM 소속 코어들이 공유 메모리로 vm을 공유하는 원리.

---

← [2. init](02-init.md) | [목차](README.md) | 다음 → [4. allocation_init](04-vm-allocation-init.md)
