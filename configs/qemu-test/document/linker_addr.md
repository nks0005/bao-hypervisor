# `.datanocopy` / `img_addr` — 학습 노트

> **Claim:** 부트가 기록한 값을 `.data` 복사에 안 덮이게 하려고, 링커가 만든 **별도 섹션 칸**에 전역을 두고, 코드는 그 칸에 **런타임 값**만 채운다.  
> **이 레포 이름:** `.datanocopy` (표준 고유명 아님 ≈ named section / noinit 계열 관례)

관련 코드: `src/linker.ld`, `src/core/mem.c`, `src/arch/armv8/aarch64/boot.S`, `src/arch/armv8/cpu.c` (`CPU_MASTER`도 동일 패턴)  
다음 사용처: [cpu_wake.md](cpu_wake.md) — `img_addr` → PSCI `CPU_ON` entry

---

## 0. 30초 복습

| 구분 | 한 줄 |
|---|---|
| **칸 (`&img_addr`)** | 링커가 이미지 안 어디에 두었는가 (섹션 `.datanocopy`) |
| **값 (`img_addr`)** | 부트가 적은 “이미지 로드 베이스” (QEMU면 흔히 `0x40000000`) |
| **왜 일반 `.data` 안 씀** | NVM→RAM `.data` copy가 부트 기록을 **초기값으로 덮을 수 있음** |

혼동 금지: **`.datanocopy` ≠ `0x40000000`**. 섹션 이름과 저장 값은 무관.

---

## 1. 멘탈 모델 (슬롯 vs 페이로드)

```text
링커:  “메모칸을 이미지 레이아웃에 배치한다”
코드:  “칸에 숫자를 쓴다 / 읽는다”
로더:  “이미지 전체를 RAM 어디(예: 0x40000000)에 올린다”
```

```text
bao 이미지
├─ .text …
├─ .data          ← CRT/부트가 copy·재초기화할 수 있는 구역
└─ .datanocopy
      img_addr[]  ← 칸 (링크 VA 예: 0xfd80…19000)
           ↑
    boot.S가 여기다 로드 베이스를 store
```

QEMU 로드 후 물리 대략: `PA(&img_addr) ≈ 0x40000000 + 섹션오프셋` (빌드마다 오프셋은 ELF로 확인).

---

## 2. Why (설계 이유) — 스타일 아님

| 압력 | 대응 |
|---|---|
| 로드 주소는 **보드/로더마다 다름** → 소스에 PA 하드코딩 금지 | `adrp _image_start`로 **실행 중** 측정 |
| 측정한 값을 **이후에도** 여러 코어/mem/PSCI가 씀 | 전역 `img_addr` |
| 그 전역이 `.data` copy에 초기화되면 **측정값이 증발** | 섹션을 copy 대상 밖으로 → `.datanocopy` |

같은 바구니: `img_addr`, `data_addr`, `CPU_MASTER`.

업계 용어 메모: *named/custom section*, 툴체인에 따라 *.noinit* 와 동기 유사. bao 고유 브랜드명 아님.

---

## 3. 누가 무엇을 하나 (계약)

| 주체 | Must | Must not |
|---|---|---|
| **`linker.ld`** | `.datanocopy`를 data-copy 밖·로드 이미지 안에 둠 | 칸 안에 로드 PA를 “넣어 둔다”고 가정 |
| **C 선언** | `section(".datanocopy")` | 로드 PA 리터럴을 초기값으로 박기 |
| **`boot.S`** | 한 번 `str`로 값 기록 (`[boot] 2`) | 섹션 레이아웃 재정의 |
| **소비 코드** | **값** `img_addr` 사용 (PSCI entry 등) | `&img_addr`를 entry로 착각 |

---

## 4. 앵커 스니펫 (이 레포)

**링커 — 칸**

```ld
/* src/linker.ld */
.datanocopy : ALIGN(PAGE_SIZE) {
    *(.datanocopy)   /* early boot write; must survive later .data copy */
    . = ALIGN(PAGE_SIZE);
}
```

배치 순서(개념): `.data` → **`.datanocopy`** → `_image_load_end` → `.vm_images` → `.bss`

**선언 — 칸을 섹션에 넣기**

```c
/* src/core/mem.c */
vaddr_t img_addr __attribute__((section(".datanocopy")));
```

**기록 — 값 채우기**

```asm
/* src/arch/armv8/aarch64/boot.S */
adrp x1, _image_start   /* 실제 로드 베이스 → x1 */
adr  x2, img_addr       /* &img_addr */
str  x1, [x2]           /* img_addr = 베이스 */
```

**소비 — 값 사용**

```c
cpu_arch_init(cpu_id, img_addr);
/* → psci_cpu_on(mpidr, load_addr=img_addr, 0)  secondary PC */
```

---

## 5. 주소 세 종류 (디버그할 때)

| 이름 | 예 (qemu-test 감각) | 의미 |
|---|---|---|
| 이미지 로드 베이스 | `0x40000000` | QEMU가 bao를 올린 PA = **`img_addr` 값** |
| `&img_addr` (early) | `0x40019xxx` | 칸의 PA |
| `&img_addr` (MMU ON) | `0xfd8000019000` | 칸의 hyp VA (ELF `.datanocopy` Address) |

`adr`/`adrp`는 심볼의 “링크 스크립트 상수 VA”를 맹신하지 않고, **현재 PC 기준**으로 칸/이미지 위치를 잡는다 (부트 초반 MMU off에서 특히 중요).

---

## 6. 실패 모드 → 증상

| 실수 | 증상 |
|---|---|
| `img_addr`를 일반 `.data`에 둠 | secondary wake entry가 0/쓰레기 → 부트 이상 (copy 후) |
| PSCI에 `&img_addr` 전달 | entry가 “칸 주소”라 이미지 입구가 아님 |
| 로드 PA 하드코딩 | 다른 로드 베이스 보드에서 전부 깨짐 |
| `.datanocopy`를 로드 이미지 밖/bss처럼 취급 | early `str`이 abort 또는 값 유실 |

검증: `llvm-readelf -S bao.elf` → `.datanocopy` Address/Off; `boot` 직후 `img_addr` 값 == `adrp`로 본 베이스.

---

## 7. Self-check (답 보지 말고)

1. 링커가 보장하는 것과 보장하지 않는 것은?  
2. `.datanocopy`와 `0x40000000` 관계를 한 문장으로?  
3. 왜 `CPU_MASTER`도 같은 섹션인가?  
4. secondary의 entry PC는 `&img_addr`인가 `img_addr`인가?

<details><summary>답</summary>

1. 보장: 심볼용 **저장 칸의 레이아웃 위치**. 비보장: 칸 **내용이 로드 베이스**일 것.  
2. 무관. 전자는 섹션/칸, 후자는 boot이 칸에 쓴 **값**.  
3. 부트가 정한 master id도 `.data` copy에 덮이면 안 되므로.  
4. **`img_addr` 값** (이미지 입구). `&img_addr`는 변수 슬롯.

</details>

---

## 8. 나중에 다시 올 때

- **기억:** 칸(섹션) vs 값(부트 기록) / `.data` copy 회피가 why  
- **열어볼 것:** `linker.ld` `.datanocopy`, `mem.c` 선언, `boot.S` `str` to `img_addr`  
- **연결:** [cpu_wake.md](cpu_wake.md), [load.md](load.md) `[boot] 2`
