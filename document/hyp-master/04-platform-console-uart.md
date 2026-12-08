# 4. platform_init + console_init — 보드 하드웨어와 출력 경로

← [3. mem_init](03-memory-pagepool-config.md) | [목차](README.md) | 다음 → [5. interrupts](05-interrupts-gic.md)

- **주체**: hyp master
- **하는 일**: UART용 핀 mux·클럭 설정(플랫폼별) → UART MMIO 맵·초기화·enable → 배너 출력
- **코드**: `src/core/platform.c`, `src/platform/s32z270/platform.c`, `src/core/console.c`, `src/core/init.c`

---

## 배경 지식 1 — MMIO와 device memory

SoC의 주변장치(UART, GIC, 클럭 컨트롤러…)는 **레지스터를 메모리 주소에 매핑**해 노출한다(MMIO, Memory-Mapped I/O). CPU 입장에선 특정 물리주소에 load/store하는 것이 곧 장치 조작이다.

```c
uart->DR = 'A';        // UART 데이터 레지스터에 쓰기 = 문자 1개 전송
val = gicd->CTLR;      // GIC distributor 제어 레지스터 읽기
```

단, MMIO 주소를 CPU의 가상주소 공간에서 쓰려면 페이지테이블에 맵핑해야 하고, 이때 **device memory** 속성으로 맵한다:

| 속성 | 일반 RAM (normal) | 장치 (device) |
|------|-------------------|----------------|
| 캐시 | 함 | **안 함** — 레지스터 값이 하드웨어에 의해 바뀌므로 캐시하면 옛 값을 읽음 |
| 재배치/합치기 | 허용 | **금지** — 쓰기 순서·횟수 자체가 의미(같은 레지스터에 두 번 쓰기를 한 번으로 합치면 안 됨) |
| Bao API | `mem_alloc_map` | **`mem_alloc_map_dev`** |

Bao에서 `SEC_HYP_GLOBAL` 등의 섹션 인자는 이 맵핑을 hyp 주소공간 어디에 둘지의 관리 단위다.

## 배경 지식 2 — UART가 동작하려면: 핀과 클럭

UART(시리얼 포트)는 가장 단순한 출력 장치지만, "데이터 레지스터에 쓰면 나간다"까지 두 가지 하드웨어 전제가 필요하다.

**(a) 핀 mux (iomux)**: SoC의 물리 핀 하나는 여러 내부 모듈(UART, SPI, GPIO…)이 공유한다. 어느 핀을 UART TX/RX에 연결할지 **mux 레지스터로 선택**해야 신호가 밖으로 나간다.

**(b) 클럭**: UART의 전송 속도(baud rate)는 입력 클럭을 분주해서 만든다. 클럭 컨트롤러에서 소스(FIRC 등)를 고르고 divider를 켜줘야 UART가 정확한 속도로 동작한다.

```
[클럭 소스 FIRC] → [MC_CGM: 선택+분주] → [UART 모듈] → [핀 mux SIUL2] → 물리 TX 핀 → PC의 시리얼 터미널
```

그래서 순서가 **`platform_init`(핀·클럭) → `console_init`(UART 레지스터 초기화)** 로 고정(init.c L27–29). 뒤집히면 살아있지 않은 하드웨어에 설정을 쓰는 셈이다.

> 이 레포의 s32z270은 NXP의 **LINFLEXD** UART(`drivers/linflexd_uart.h`). QEMU virt 등의 PL011과 레지스터는 다르지만 "데이터 레지스터에 문자 쓰기" 모델은 동일.

## 배경 지식 3 — 여러 코어가 동시에 printf하면: 출력 직렬화

`console_printk`는 코어들이 동시에 호출할 수 있다. 두 코어의 문자가 바이트 단위로 섞이면 로그는 해독 불가가 된다. 그래서 **console_lock 스핀락**으로 한 메시지 출력 전체를 직렬화한다(파일 2 배경 지식 2).

```
master:  console_init (UART 맵+초기화+enable) → console_ready = true
전원:    console_write는 console_ready가 뜰 때까지 스핀 → 이후 lock 잡고 출력
```

- 초기화는 1명(master), 사용은 전원, 동시 사용은 락 — Bao의 전형 패턴.
- 터미널 규약상 개행은 `\r\n`(CR+LF)이 필요 → `console_write`가 `\n` 앞에 `\r`을 자동 삽입.
- `weak` attribute: `platform_config_init`, `platform_default_init` 등을 코어가 기본 구현(대부분 no-op)으로 제공하고, 플랫폼이 필요하면 재정의하는 패턴. Bao 전반(mem_color_hypervisor, interrupts_arch_ipi_init…)에 반복 등장.

---

## 실제 코드

### (a) platform_init → platform_default_init (platform.c L19–23, s32z270 L91–98)

```c
 19 │ void platform_init(void)
 20 │ {
 21*│     platform_default_init();    // 플랫폼 구현 (아래)
 22 │     platform_config_init();     // weak, 기본 no-op
 23 │ }
```

이 레포의 ARM 플랫폼 s32z270:

```c
 91 │ void platform_default_init(void)
 92 │ {
 93*│     if (cpu_is_master()) {
 94*│         plat_iomux();     // UART TX/RX 핀 mux
 95 │
 96*│         plat_clock();     // UART 클럭 소스·분주
 97 │     }
 98 │ }
```

### (b) plat_iomux — 핀을 UART에 연결 (s32z270 L55–69)

```c
 55 │ static void plat_iomux(void)
 56 │ {
 57 │     /* Configure IOMUX settings for console (UART TX Pin) */
 58 │     /* Map SIUL2_5 region */
 59*│     mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, (uint32_t)INVALID_VA, (uint32_t)SIUL2_5_BASE,
 60 │         NUM_PAGES(sizeof(struct siul2_hw)));
 61 │
 62*│     siul2_5->MSCR[UART_TX_PIN] = SIUL2_MSCR_TX;
 63*│     siul2_5->MSCR[UART_RX_PIN] = SIUL2_MSCR_RX;
 64*│     siul2_5->IMCR[SIUL2_IMCR_UART9_RX_OFF] = SIUL2_IMCR_RX;
 65 │
 66 │     /* Unmap SIUL2_5 region */
 67*│     mem_unmap(&cpu()->as, SIUL2_5_BASE, NUM_PAGES(sizeof(struct siul2_hw)), MEM_DONT_FREE_PAGES);
 68 │ }
```

**해석** — 배경 지식 1의 `mem_alloc_map_dev`로 핀 컨트롤러(SIUL2)를 잠시 맵핑 → TX/RX 핀을 UART 기능으로 설정(L62–64) → 설정이 끝난 레지스터 창은 즉시 언맵(L67). "맵핑 → 최소한의 조작 → 언맵"은 Bao의 MMIO 접근 패턴.

### (c) plat_clock — 클럭 선택·분주 (s32z270 L71–89)

```c
 71 │ static void plat_clock(void)
 72 │ {
...
 79*│     mc_cgm_5->MUX_2_CSC = MC_CGM_5_MUX_2_CSC_SAFE;      // 소스 선택(FIRC 계열)
 80 │     while ((mc_cgm_5->MUX_2_CSC & MC_CGM_5_MUX_2_CSS_SWIP) != 0)
 81 │         ;                                               // 전환 완료 폴링
...
 84*│     mc_cgm_5->MUX_2_DC_0 = MC_CGM_5_MUX_2_DC_0_DE;      // divider enable
...
 88*│     mem_unmap(&cpu()->as, MC_CGM_5_BASE, ...);
 89 │ }
```

**해석** — 클럭 전환 스위치가 안정될 때까지 상태 비트 폴링(L80–81) 후 divider enable. 장치 레지스터의 "busy" 비트를 기다리는 것도 MMIO 프로그래밍의 일상.

### (d) console_init — UART 개설 (console.c L21–40)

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

- **L28–29**: UART 레지스터 블록을 hyp 주소공간에 device memory로 맵핑. 파일 3의 페이지 풀이 먼저여야 하는 이유(맵핑에 페이지테이블 할당이 필요).
- **L31**: fence — 맵핑·설정이 `console_ready`보다 먼저 관측되도록(파일 1 배경 지식 4).
- **L33–34**: 드라이버 초기화 + 송수신 enable.
- **L36**: `console_ready = true` →
- **L39**: 배리어로 "콘솔 준비됨"을 전원에게 확정.

### (e) 출력 경로 — console_write / console_printk (console.c L43–71)

```c
 43 │ void console_write(const char* buf, size_t n)
 44 │ {
 45*│     while (!console_ready)
 46 │         ;                       // master가 열 때까지 스핀
 47 │     for (size_t i = 0; i < n; i++) {
 48*│         if (buf[i] == '\n') {
 49*│             uart_putc(uart, '\r');   // CR 자동 삽입
 50 │         }
 51*│         uart_putc(uart, (int8_t)buf[i]);
 52 │     }
 53 │ }
...
 64*│     spin_lock(&console_lock);        // 메시지 단위 직렬화
...
 69*│     spin_unlock(&console_lock);
```

### (f) 배너 — init.c L31–33

```c
 31*│     if (cpu_is_master()) {
 32 │         console_printk("Bao Hypervisor %s (%s - %s)\n\r", BAO_VERSION, __DATE__, __TIME__);
 33 │     }
```

콘솔이 열린 직후 master가 1회 출력. 시리얼 로그에서 Bao 부팅의 첫 관측 신호다.

---

## 왜 master만인가 — 이 단계 요약

| 작업 | 1명인 이유 |
|------|-----------|
| 핀 mux·클럭 | 보드 전역 하드웨어 상태. 여럿이 쓰면 설정 경합 |
| UART 맵·초기화·enable | UART는 보드에 1개. 중복 맵/초기화 방지 + `console_ready` publish 책임 |
| 배너 | 부팅 배너는 1회면 충분 |

## 이해 체크

1. MMIO를 일반 RAM처럼 캐시 가능하게 맵하면 어떤 오동작이 나나? → 레지스터 읽기가 캐시된 옛 값을 반환하고, 쓰기가 합쳐지거나 재배치돼 장치가 기대와 다르게 동작.
2. `platform_init`이 `console_init`보다 앞인 이유는? → UART의 전제인 핀 mux·클럭을 먼저 준비해야 컨트롤러 초기화가 의미 있음.
3. `console_ready` 플래그와 L39 배리어가 둘 다 필요한 이유는? → 플래그는 `console_write`의 스핀 조건, 배리어는 '초기화 완료 후 진행'이라는 단계 순서 보장. 역할이 다름.
4. 여러 코어의 로그가 안 섞이는 원리는? → `console_lock` 스핀락이 메시지 단위로 직렬화.

---

← [3. mem_init](03-memory-pagepool-config.md) | [목차](README.md) | 다음 → [5. interrupts_init — GIC](05-interrupts-gic.md)
