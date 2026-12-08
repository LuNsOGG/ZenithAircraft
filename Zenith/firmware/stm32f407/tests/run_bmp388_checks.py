"""Run ARM sensor and CSV logger checks on Unicorn with simulated devices.

Requires Python and unicorn==2.1.4. Dependencies may be installed ONLY in
build/checks/python_deps with pip --target; this script never installs packages,
flashes, deletes files, or connects to a debugger. GCC tools are located under
LOCALAPPDATA/stm32cube/bundles, or supplied via --toolchain-bin.
"""
import argparse
from decimal import Decimal, getcontext
import os
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build" / "checks" / "acquisition"
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / "build" / "checks" / "python_deps"))
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--toolchain-bin", type=Path)
args = parser.parse_args()
if args.toolchain_bin:
    tools = args.toolchain_bin
else:
    candidates = sorted((Path(os.environ["LOCALAPPDATA"]) / "stm32cube/bundles/gnu-tools-for-stm32").glob("*/bin"))
    tools = candidates[-1]

# Independent high-precision polynomial evaluation and calibration scaling.
# Vectors cover all fourteen nonzero coefficients, including signed ones.
getcontext().prec = 60
D = Decimal
q = lambda value, exponent: D(value) / (D(2) ** exponent)
t1, t2, t3 = q(25000, -8), q(20000, 30), q(-5, 48)
c = [q(16500-16384, 20), q(16300-16384, 29), q(7, 32), q(-3, 37),
     q(12500, -3), q(500, 6), q(-12, 8), q(6, 15), q(-900, 48), q(7, 48), q(-4, 65)]
vectors = []
for raw_t in (5000000, 6400000, 7700000, 10000000):
    dt = D(raw_t) - t1
    temp = dt*t2 + dt*dt*t3
    for raw_p in (0, 4000000, 8000000, 16000000):
        p = D(raw_p)
        pressure = c[4] + c[5]*temp + c[6]*temp**2 + c[7]*temp**3
        pressure += p*(c[0] + c[1]*temp + c[2]*temp**2 + c[3]*temp**3)
        pressure += p**2*c[8] + p**2*temp*c[9] + p**3*c[10]
        vectors.append(f"{{{raw_p}U, {raw_t}U, {float(pressure):.17g}, {float(temp):.17g}}}")
altitude_vectors = []
height = lambda pressure: D("44307.69396") * (1 - (pressure / D(101325)) ** D("0.190284"))
for pressure in (84000, 83990, 84010, 101325, 30000, 125000):
    relative = height(D(pressure)) - height(D(84000))
    altitude_vectors.append(f"{{{pressure}.0, {float(relative):.17g}}}")
noisy_mean = D(84000) - D(2) / D(601)
noisy_std = ((D(601) * 4 - D(4) / D(601)) / D(600)).sqrt()
(OUT / "golden_vectors.h").write_text(
    "static const struct {uint32_t p,t; double pressure,temperature;} golden[] = {\n" +
    ",\n".join(vectors) + "\n};\n" +
    "static const struct {double pressure,relative;} altitude_golden[] = {\n" +
    ",\n".join(altitude_vectors) + "\n};\n" +
    f"static const double noisy_mean = {float(noisy_mean):.17g};\n" +
    f"static const double noisy_std = {float(noisy_std):.17g};\n", encoding="ascii")
linker_template = """ENTRY(Test_Run)
MEMORY { FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 1M
         RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 128K }
SECTIONS {
 .text : { *(.text*) *(.rodata*) } > FLASH
 .ARM.exidx : { *(.ARM.exidx*) } > FLASH
 .data : { *(.data*) } > RAM AT> FLASH
 .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
 _end = ALIGN(8);
 _estack = ORIGIN(RAM) + LENGTH(RAM);
 _Min_Stack_Size = 4K;
}
"""


def run_checks(name, sources, minimum, ram_kib=128):
    linker = OUT / f"{name}.ld"
    linker.write_text(linker_template.replace("LENGTH = 128K", f"LENGTH = {ram_kib}K"), encoding="ascii")
    elf = OUT / f"{name}.elf"
    subprocess.run([str(tools / "arm-none-eabi-gcc.exe"), "-mcpu=cortex-m3", "-mthumb", "-mfloat-abi=soft",
        "-std=gnu11", "-O0", "-g3", "-Wall", "-Wextra", "-Werror", "-ffunction-sections", "-fdata-sections",
        "-ICore/Inc", f"-I{OUT}", "-isystem", "ThirdParty/fatfs", *sources,
        "-nostdlib", f"-Wl,-T,{linker}", "-Wl,--gc-sections", "-Wl,-u,Test_Done",
        "-Wl,--start-group", "-lc", "-lm", "-lgcc", "-Wl,--end-group", "-o", str(elf)],
        cwd=ROOT, check=True)
    nm = subprocess.check_output([str(tools / "arm-none-eabi-nm.exe"), "-n", str(elf)], text=True)
    symbols = {parts[2]: int(parts[0], 16) for line in nm.splitlines() if len(parts := line.split()) == 3}

    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    uc.mem_map(0x08000000, 0x100000)
    uc.mem_map(0x20000000, ram_kib * 1024)
    data = elf.read_bytes()
    assert data[:5] == b"\x7fELF\x01", "Expected ELF32"
    phoff = struct.unpack_from("<I", data, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 42)
    for i in range(phnum):
        kind, offset, vaddr, _, filesz, _, _, _ = struct.unpack_from("<8I", data, phoff + i * phentsize)
        if kind == 1 and filesz:
            uc.mem_write(vaddr, data[offset:offset + filesz])
    uc.reg_write(UC_ARM_REG_SP, 0x20000000 + ram_kib * 1024)
    uc.reg_write(UC_ARM_REG_LR, symbols["Test_Done"] | 1)
    uc.emu_start(symbols["Test_Run"] | 1, symbols["Test_Done"], count=150000000)
    assert uc.reg_read(UC_ARM_REG_PC) == symbols["Test_Done"], f"{name}: instruction limit reached"
    count, failures, first = [struct.unpack("<I", uc.mem_read(symbols[key], 4))[0]
                             for key in ("test_count", "test_failures", "test_first_failure")]
    print(f"{name}: {count} assertions, {failures} failures; first failing C line: {first}")
    return failures == 0 and count >= minimum


acquisition_ok = run_checks("checks", ["tests/check_bmp388.c", "Core/Src/bmp388.c",
                                       "Core/Src/application.c", "Core/Src/barometric_altitude.c"], 183)
imu_ok = run_checks("bmi160_checks", ["tests/check_bmi160.c", "Core/Src/bmi160.c"], 30)
gps_ok = run_checks("bz251_checks", ["tests/check_bz251.c", "Core/Src/bz251.c"], 50)
mag_ok = run_checks("qmc5883_checks", ["tests/check_qmc5883.c", "Core/Src/qmc5883.c"], 20)
cdc_ok = run_checks("gps_cdc_checks", [
    "-DSTM32F407xx", "-Wno-unused-parameter", "-Iusb",
    "-isystem", "ThirdParty/tinyusb/src", "-isystem", "ThirdParty/cmsis_device_f4/Include",
    "-isystem", "ThirdParty/cmsis_core/CMSIS/Core/Include", "-Wl,-u,_printf_float",
    "tests/check_gps_cdc.c", "Core/Src/serial_output.c", "Core/Src/sysmem.c", "Core/Src/syscall.c",
], 30)
# The logger harness also holds the mock card and an exported CSV in emulated RAM.
logger_ok = run_checks("sd_logger_checks", ["tests/check_sd_logger.c", "Core/Src/sd_logger.c",
                                           "ThirdParty/fatfs/ff.c", "Core/Src/sysmem.c",
                                           "Core/Src/syscall.c"], 30, ram_kib=256)
if not acquisition_ok or not imu_ok or not gps_ok or not mag_ok or not cdc_ok or not logger_ok:
    raise SystemExit(1)
