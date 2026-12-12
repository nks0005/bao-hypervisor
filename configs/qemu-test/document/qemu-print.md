# QEMU print — PL011 MMIO

> **Claim:** 터미널 출력은 시스템콜이 아니다. **QEMU virt가 PL011을 `0x09000000` MMIO로 제공**하고, 코드가 **UARTDR에 store**, `-serial stdio`가 그걸 호스트 터미널에 잇는다.  
> **감각:** “주소에 쓰면 장치가 반응한다” = MMIO.

코드: `boot_trace` / `console.c` / `guest.S`, `virt_desc.c`, `configs/run/run.sh`  
연결: [load.md](load.md) 관측 순서

---

## 0. 30초 복습

| 역할 | 하는 일 |
|---|---|
| QEMU `-M virt` | PL011 UART0 @ **`0x09000000`** |
| `-serial stdio` | UART ↔ 터미널 (전선) |
| 우리 코드 | `UARTDR`에 바이트 store (드라이버) |

```text
CPU store → PL011 MMIO → QEMU serial backend → run.sh 창
```

---

## 1. 멘탈 모델

```text
코드          QEMU 가짜 SoC            호스트
strb 'A'  →  PL011 @ 0x09000000  →  -serial stdio → 터미널
```

RAM store vs MMIO store: CPU 명령은 같음. **그 PA에 RAM이 붙었는지 / 장치가 붙었는지**만 다름.

`volatile`: 장치가 매번 반응해야 해서 컴파일러가 store를 합치거나 지우면 안 됨.

---

## 2. Why 세 갈래가 같은 UART를 쓰나

qemu-test는 **smoke**라 hyp·guest가 UART0을 공유한다. 실서비스면 보통 파티션.

| 갈래 | 누가 | 언제 | map |
|---|---|---|---|
| **A** `BOOT_TRACE` | `boot.S` / `boot_trace.c` | console 전·후 | early phys / study identity |
| **B** hyp console | `console_printk` | `console_init` 후 | hyp device map |
| **C** guest | `guest.S` | `ERET` 후 | Stage-2 passthrough |

---

## 3. 앵커

**보드 서술**

```c
/* virt_desc.c */
.console = { .base = 0x9000000 }
```

**레지스터**

| Off | 이름 | 용도 |
|---|---|---|
| `+0x00` | UARTDR | TX 데이터 |
| `+0x18` | UARTFR | bit5 **TXFF** = FIFO full → 폴링 |

**직출력 (A)** — `boot_trace.c` / 과거 `init_trace`와 동일 규약:

```c
while (uart[0x18/4] & (1u<<5)) {}
*(volatile uint8_t*)uart = c;
```

**guest (C)**

```asm
ldr  x0, =0x09000000
strb w2, [x0]
```

**호스트 연결** (`run.sh`): `-display none -serial stdio`  
(`-nographic`는 모니터 mux → Ctrl-C가 게스트로 감)

---

## 4. map이 있어야 store가 산다

| 시점 | 조건 |
|---|---|
| MMU OFF | PA `0x09000000` 직접 |
| EL2 MMU ON | hyp PT에 device 매핑 (`console_init` 또는 `BOOT_TRACE` flat) |
| Guest EL1 | IPA `0x9000000` + Stage-2 → 같은 PA (`config.c` devs) |

map 없음 → Data Abort (예: `CONFIG=null` + 콘솔 미지도).

---

## 5. 관측 순서

```text
[boot]/[init]/[sync]/[psci]  ← A
Bao Hypervisor …               ← B
guest: hello …                 ← C
```

---

## 6. 실패 모드

| 증상 | 체크 |
|---|---|
| 완전 무출력 | `-serial stdio` / 주소 `0x09000000` |
| hyp만 있고 guest 없음 | Stage-2 dev / guest 크래시 |
| 글자 깨짐 | 멀티코어 UART 경쟁 (락 없는 guest vs hyp) |
| Abort FAR≈`0x18` | UARTFR 오프셋까지 갔으나 base map 실패 패턴 |

---

## 7. Self-check

1. `printf`가 아니려면 CPU는 무엇을 하나?  
2. QEMU와 `-serial stdio` 역할 차이는?  
3. guest store가 장치에 닿으려면 뭐가 열려야 하나?

<details><summary>답</summary>

1. PL011 MMIO(UARTDR)에 store.  
2. QEMU=장치+맵, serial=호스트 전선.  
3. Guest Stage-1 + bao Stage-2 device passthrough.

</details>

---

## 8. 재방문

- **기억:** MMIO store / 같은 UART 세 갈래 / map 필수  
- **다음 감각:** GIC도 MMIO (`0x08000000`…). Stage-2 device = “guest store → 어느 PA”
