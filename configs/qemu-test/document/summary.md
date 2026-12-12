# boot → cpu_init 요약

| 단계 | 한 줄 |
|---|---|
| **boot.S** | master만 early 세팅(img_addr·PT·BSS·barrier); secondary는 아직 잠 |
| **init → cpu_init** | per-CPU 세팅 후 master가 **MPIDR→SMC(`CPU_ON`, entry=`img_addr`)** 로 secondary 깨움 |
| **깨운 뒤** | secondary도 같은 `boot.S`→`cpu_init`; master가 `cpu_glb_sync` 만들고 **전 코어 barrier 합류** |

한 줄: **boot으로 master 준비 → cpu_init에서 PSCI로 나머지 깨움 → cpu_glb에서 첫 합류.**
