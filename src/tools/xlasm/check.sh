#!/bin/bash
# The translator's embedded IRQ entry words (irqregs_code in xlate.c) must equal
# the assembled src/tools/xlasm/irqregs.s, word for word (review D2). Needs env.sh.
set -eu
cd "$(dirname "$0")/../../.."
d=$(mktemp -d "${TMPDIR:-/tmp}/xlasm.XXXXXX")
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$d"' EXIT
arm-none-eabi-as -mcpu=arm946e-s src/tools/xlasm/irqregs.s -o "$d/irq.o"
arm-none-eabi-objcopy -O binary -j .text "$d/irq.o" "$d/irq.bin"
python3 - "$d/irq.bin" <<'PYTHON'
import pathlib, re, struct, sys
c = pathlib.Path('src/arm9/source/xlate.c').read_text()
m = re.search(r'irqregs_code\[(\d+)\]\s*=\s*\{([^}]+)\}', c)
words = [int(x.strip(), 0) for x in re.sub(r'//[^\n]*', '', m[2]).split(',') if x.strip()]
if len(words) != int(m[1]) or struct.pack('<%dI' % len(words), *words) != pathlib.Path(sys.argv[1]).read_bytes():
    sys.exit("XLASM FAIL: irqregs_code differs from irqregs.s")
print(len(words), 'words match')
PYTHON
