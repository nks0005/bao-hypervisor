# 6. B — vm_cpu_init

← [5. A vm_master_init](05-a-vm-master-init.md) | [목차](README.md) | 다음 → [7. C vm_vcpu_init](07-c-vm-vcpu-init.md)

- **주체**: 해당 VM 소속 전원
- **요약**: vm->cpus 비트맵에 자기 물리 비트를 켬 (전원)
- **왜 필요한가**: C의 vCPU 번호가 '낮은 물리 ID부터 센 순위'라서, 이 비트맵이 완성되기 전엔 번호를 확정할 수 없음.
- **동기화**: 직후 `cpu_sync_barrier(&vm->sync)` — 소속 전원이 비트를 켠 뒤에야 C로.

**개념 보충**

- 비트맵 하나가 '이 VM의 물리 코어 집합'. 런타임에도 계속 쓰임: `vm_msg_broadcast`(IPI 브로드캐스트), VGIC의 IRQ 라우팅(어느 pCPU로 보낼지) 등.
- 이 시점엔 코어들이 이미 동시에 돌고 있으므로(부팅은 끝난 상태) spinlock 필수.

## `src/core/vm.c` (L28–33)

```c
28 │ static void vm_cpu_init(struct vm* vm)
29 │ {
30 │     spin_lock(&vm->lock);
31*│     vm->cpus |= (1UL << cpu()->id);
32 │     spin_unlock(&vm->lock);
33 │ }
```

**해석**

- **L31** — 각 코어가 자기 비트만 OR. 전원이 지나야 '이 VM에 실제로 붙은 물리 코어 집합'이 완성.
- **L30/32** — 동시에 여러 코어가 OR 하므로 spinlock — 이 시점부턴 코어들이 동시에 돌고 있음.

---

← [5. A vm_master_init](05-a-vm-master-init.md) | [목차](README.md) | 다음 → [7. C vm_vcpu_init](07-c-vm-vcpu-init.md)
