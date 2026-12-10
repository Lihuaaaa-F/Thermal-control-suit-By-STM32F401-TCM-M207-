#!/bin/bash
# exp_old.sh — 用修改前（提交 b3d0b5e 的驱动）的 m207_core.c / m207_service.h 编并跑同一份实验 exp_elec_sched.c，
# 得到"修改前"的对照数字。修改前的源码用 git show 取到临时目录，不碰工作树。
# 用法：bash exp_old.sh [提交号]      提交号缺省是 b3d0b5e（2026-12-10 交付档的驱动；跑出 exp_table_before.txt 时 HEAD 就是它）
set -u
BASE=${1:-b3d0b5e}
REPO=/d/Espressif/ws/tcs
cd "$REPO/esp32" || exit 1
OUT=build/tests_m207
OLD=/tmp/tcsui/old
mkdir -p "$OUT" "$OLD/include"
git -C "$REPO" show "$BASE:esp32/components/tcs_m207/m207_core.c" > "$OLD/m207_core.c" || exit 1
git -C "$REPO" show "$BASE:esp32/components/tcs_m207/include/m207_service.h" > "$OLD/include/m207_service.h" || exit 1
VARS64='C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
cmd_line="cl /nologo /W3 /std:c11 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DTCS_UNIT_TEST /I\"$(cygpath -w "$OLD/include")\""
for d in tcs_m207/include tcs_tmp117/include tcs_fan/include tcs_core tcs_link/include tcs_link tcs_web/include tcs_core/include; do
    cmd_line="$cmd_line /I..\\..\\components\\$d"
done
for s in tests/exp_elec_sched.c components/tcs_m207/m207_proto.c components/tcs_core/control.c components/tcs_core/pump_policy.c components/tcs_core/control_manual.c components/tcs_core/param_registry.c components/tcs_core/post_pure.c components/tcs_link/proto.c; do
    cmd_line="$cmd_line \"$(cygpath -w "$PWD/$s")\""
done
cmd_line="$cmd_line \"$(cygpath -w "$OLD/m207_core.c")\" /Fe:exp_elec_old.exe"
{
    echo '@echo off'
    echo "call \"$VARS64\" >nul 2>&1"
    echo "cd /d \"$(cygpath -w "$PWD/$OUT")\""
    echo "$cmd_line"
    echo 'exit /b %ERRORLEVEL%'
} > "$OUT/exp_old_compile.bat"
if ! cmd //c "$(cygpath -w "$PWD/$OUT")\\exp_old_compile.bat" > "$OUT/exp_old_cl.log" 2>&1; then
    echo "COMPILE FAIL"; tail -20 "$OUT/exp_old_cl.log" | cut -c1-200; exit 1
fi
tail -2 "$OUT/exp_old_cl.log" | cut -c1-160
"./$OUT/exp_elec_old.exe"
