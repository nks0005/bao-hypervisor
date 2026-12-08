# 10. F — regions / dev / ipc / remio

← [9. E vm_arch_init](09-e-vm-arch-init.md) | [목차](README.md) | 다음 → [11. vcpu_run](11-vcpu-run-eret.md)

- **주체**: VM master만
- **요약**: config의 regions/devs를 stage-2에 실제로 맵하고 IRQ 소유권 등록 (master만)
- **왜 필요한가**: 게스트가 '진짜 보드'처럼 보이게 만드는 마지막 조립. 맵된 것만 보이고, 맵지 않고 에뮬 등록된 것만 trap됨.
- **동기화**: 마지막 `cpu_sync_and_clear_msgs(&vm->sync)` 후 `vm_init` return.

**개념 보충**

- **맵(장착)과 에뮬(가로채기)의 양면**이 Bao 장치 가상화의 전부: 맵하면 빠르고(pass-through), 안 맵고 에뮬 등록하면 느리지만 제어됨.
- F는 master 혼자 페이지테이블을 쓰는 구간. secondary는 다음 배리어에서 대기 — PTE가 다 깔리기 전엔 아무도 게스트로 못 내려감.

## `src/core/vm.c` — vm_init_mem_regions (L154–166)

```c
154 │ static void vm_init_mem_regions(struct vm* vm, const struct vm_config* vm_config)
155 │ {
156 │     for (size_t i = 0; i < vm_config->platform.region_num; i++) {
157 │         struct vm_mem_region* reg = &vm_config->platform.regions[i];
158*│         bool img_is_in_rgn =
159*│             range_in_range(vm_config->image.base_addr, vm_config->image.size, reg->base, reg->size);
160 │         if (img_is_in_rgn) {
161*│             vm_map_img_rgn(vm, vm_config, reg);
162 │         } else {
163*│             vm_map_mem_region(vm, reg);
164 │         }
165 │     }
166 │ }
```

**해석**

- **L156–159** — `config.regions[]` 순회 + 게스트 이미지가 포함된 region인지 판별.
- **L160–163** — 이미지 region은 inplace 맵 또는 load→runtime 복사(`vm_map_img_rgn`), 나머지는 base에 phys 맵(`vm_map_mem_region`). `place_phys=true`면 지정 PA, false면 페이지 풀에서 할당.

## `src/core/vm.c` — vm_init_dev (L209–238)

```c
209 │ static void vm_init_dev(struct vm* vm, const struct vm_config* vm_config)
210 │ {
211 │     for (size_t i = 0; i < vm_config->platform.dev_num; i++) {
212 │         struct vm_dev_region* dev = &vm_config->platform.devs[i];
213 │
214 │         if (DEFINED(MMIO_SLAVE_SIDE_PROT)) {
215 │             vm_arch_allow_mmio_access(vm, dev);
216*│         } else if (dev->va != INVALID_VA) {
217 │             size_t n = ALIGN(dev->size, PAGE_SIZE) / PAGE_SIZE;
218*│             mem_alloc_map_dev(&vm->as, SEC_VM_ANY, (vaddr_t)dev->va, dev->pa, n);
219 │         }
220 │
221 │         for (size_t j = 0; j < dev->interrupt_num; j++) {
222*│             if (!interrupts_vm_assign(vm, dev->interrupts[j])) {
223 │                 ERROR("Failed to assign interrupt id %d\n", dev->interrupts[j]);
224 │             }
225 │         }
226 │     }
227 │
228*│     if (io_vm_init(vm, vm_config)) {
229 │         for (size_t i = 0; i < vm_config->platform.dev_num; i++) {
230 │             struct vm_dev_region* dev = &vm_config->platform.devs[i];
231 │             if (dev->id) {
232*│                 if (!io_vm_add_device(vm, dev->id)) {
233 │                     ERROR("Failed to add device to iommu\n");
234 │                 }
235 │             }
236 │         }
237 │     }
238 │ }
```

**해석**

- **L216–219** — `va ≠ INVALID_VA`면 디바이스 PA→IPA를 stage-2에 다이렉트 맵 = pass-through. GICD처럼 va가 INVALID면 맵지 않음 → 게스트 접근이 abort → E에서 등록한 에뮬로.
- **L221–225** — 디바이스의 물리 IRQ를 이 VM 소유로 등록 — 이후 `gic_handle`이 이 IRQ를 이 VM의 LR로 inject.
- **L228–237** — IOMMU가 있으면 디바이스를 VM의 SMMU 컨텍스트에 추가 (DMA 경로도 격리).

## `src/core/vm.c` — vm_map_mem_region (L61–79)

```c
61 │ static void vm_map_mem_region(struct vm* vm, struct vm_mem_region* reg)
62 │ {
63 │     size_t n = NUM_PAGES(reg->size);
64 │
65 │     struct ppages pa_reg;
66 │     struct ppages* pa_ptr = NULL;
67*│     if (reg->place_phys) {
68*│         pa_reg = mem_ppages_get(reg->phys, n);
69 │         pa_reg.colors = reg->colors;
70 │         pa_ptr = &pa_reg;
71 │     } else {
72 │         pa_ptr = NULL;
73 │     }
74 │
75*│     vaddr_t va = mem_alloc_map(&vm->as, SEC_VM_ANY, pa_ptr, (vaddr_t)reg->base, n, PTE_VM_FLAGS);
76*│     if (va != (vaddr_t)reg->base) {
77 │         ERROR("failed to allocate vm's region at 0x%lx\n", (unsigned long)reg->base);
78 │     }
79 │ }
```

**해석**

- **L67–70** — `place_phys=true` → config가 지정한 물리주소 그대로(ppages). pass-through RAM·공유 메모리.
- **L71–72** — false → NULL 전달 = `mem_alloc_map`이 페이지 풀에서 물리 페이지를 새로 골라줌. '아무 RAM이나' region.
- **L75** — `vm->as`(D에서 만든 stage-2)의 `reg->base`(IPA)에 n페이지 매핑.
- **L76–77** — 요청한 IPA를 정확히 못 얻으면 실패 처리 — VM 주소공간은 고정 배치가 전제.

## `src/core/vm.c` — vm_init_ipc (L168–207)

```c
168 │ static void vm_init_ipc(struct vm* vm, const struct vm_config* vm_config)
169 │ {
170 │     vm->ipc_num = vm_config->platform.ipc_num;
171 │     vm->ipcs = vm_config->platform.ipcs;
172 │     for (size_t i = 0; i < vm_config->platform.ipc_num; i++) {
173 │         struct ipc* ipc = &vm_config->platform.ipcs[i];
174*│         struct shmem* shmem = shmem_get(ipc->shmem_id);
175 │         if (shmem == NULL) {
176 │             WARNING("Invalid shmem id in configuration. Ignored.\n");
177 │             continue;
178 │         }
179 │         size_t size = ipc->size;
180 │         if (ipc->size > shmem->size) {
181 │             size = shmem->size;
182 │             WARNING("Trying to map region to smaller shared memory. Truncated\n");
183 │         }
184 │
185 │         if (DEFINED(PHYS_IRQS_ONLY)) {
186 │             for (size_t j = 0; j < ipc->interrupt_num; j++) {
187 │                 if (!interrupts_vm_assign(vm, ipc->interrupts[j])) {
188 │                     ERROR("Failed to assign interrupt id %d\n", ipc->interrupts[j]);
189 │                 }
190 │             }
191 │         }
192 │
193 │         spin_lock(&shmem->lock);
194 │         shmem->cpu_masters |= (1UL << cpu()->id);
195 │         spin_unlock(&shmem->lock);
196 │
197*│         struct vm_mem_region reg = {
198*│             .base = ipc->base,
199 │             .size = size,
200*│             .place_phys = true,
201*│             .phys = shmem->phys,
202 │             .colors = shmem->colors,
203 │         };
204 │
205*│         vm_map_mem_region(vm, &reg);
206 │     }
207 │ }
```

**해석**

- **L174** — `ipc.shmem_id`로 부팅 때 만들어 둔 공유 메모리 객체 조회.
- **L197–203** — 임시 region 구성: `base` = 이 VM이 볼 IPA, `phys` = shmem의 실제 물리주소, `place_phys = true`.
- **L205** — 같은 물리 페이지를 이 VM의 IPA에 맵. 상대 VM도 자기 IPA에 같은 PA를 맵 → VM 간 zero-copy 공유 채널.

---

← [9. E vm_arch_init](09-e-vm-arch-init.md) | [목차](README.md) | 다음 → [11. vcpu_run](11-vcpu-run-eret.md)
